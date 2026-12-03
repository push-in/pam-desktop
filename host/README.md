# PAM Desktop host runtime in C

Stage 7 of [docs/rustless-plan.md](../docs/rustless-plan.md): the native host of PAM Desktop, ported from the Rust crate `pam-desktop-host` to portable C11; the Rust sources are gone. It finds or installs PHP, starts the worker, reads and verifies the manifest and bundles, and serves the host modules (`secure-storage`, `sqlite`, `websocket`, `updates`); `apply-update`, the signed updater, `.tar.gz` extraction, the HTTP client and the dev URL handlers are here too. The `ssh` module is stage 7b (`host/modules/ssh`); `adapters/ssh` plugs it into the render core next to these.

The render core and the platform backends are separate stages. `make app` (called by the top-level `make`) links them with the host into `pam-desktop`, through `adapters/backend_link.c`; on its own, `main.c` carries a weak `pam_backend_run` that says no backend is linked, so every other command works.

## Layout

| Path | What |
|---|---|
| `src/` | the host (one file per module of the Rust host it replaced: `host.c` = `main.rs`, `updater.c` = `updater.rs`, …) |
| `src/core_adapter.c`, `src/core_assumed.h` | the host modules as the core's `pd_host_module` |
| `adapters/ssh/` | the ssh module as a `pd_host_module` (see below) |
| `adapters/core_link.c` | end to end against the real core (`make core-test`) |
| `include/pam_http.h` | the HTTP client interface the core's `pd_http` takes (the core keeps a literal copy) |
| `tests/` | unit tests (`*_test.c`), the C fixture recorder, `compare.py` (Rust × C) |
| `vendor/` | SQLite, Monocypher, BearSSL (AES-GCM), Ryu, Mozilla roots; see `vendor/UPSTREAM` |

Loaded at run time, not vendored: zlib (linked), libcurl (`dlopen`) and, on Linux, libsecret (`dlopen`).

## Build and test (Linux)

```sh
make            # build/libpam_desktop_host.a and build/pam-desktop-host
make test       # unit tests and the C recorder
make asan       # the same under ASan + UBSan (build-asan/)
make glibc      # the newest glibc symbol the binary needs (must be <= 2.35)
```

Rust × C fixtures (`RUST_RECORDER` is the pinned Rust reference recorder, see [Parity](../docs/parity.md)):

```sh
python3 tests/compare.py RUST_RECORDER build/recorder WORK_DIR [only...]
PAM_RECORDER_CORE=1 python3 tests/compare.py ... sqlite secure secure-interop   # through core_adapter.c
```

`tests/keychain_interop.sh` checks that secrets written by Rust are read by C and the reverse, on a throwaway gnome-keyring inside its own D-Bus session (never the user's keyring).

## The module interface of the core

The host modules are written against `src/module_assumed.h` (`pam_module`, a `pam_reply` with `send`/`drop` pointers). The core (`norust/core-integration`, `core/include/pd_runtime.h`) takes `pd_host_module` and answers through a `pd_reply` value (inbox, generation, request). `src/core_adapter.c` bridges the two:

- `pam_core_module(module)` wraps one module (call, reset, free; the method arrives as `pd_str` and is passed on NUL terminated);
- `pam_core_modules(named, count, &names, &modules)` turns `pam_host_modules()` into the `module_names`/`modules` arrays of `pam_desktop_runtime_config`.

`src/core_assumed.h` is a copy of the core's declarations; built with `-DPAM_HOST_WITH_CORE` it includes the core's `pd_runtime.h` instead.

The ssh module (stage 7b) was written against its own assumed API (`pam_module` with `void *self`, an opaque `pam_reply`, an opaque `pam_wiremap`), whose names clash with the host's. `adapters/ssh/ssh_names.h` is forced into every ssh source (`-include`) and renames that API to `pam_sshapi_*`; `adapters/ssh/ssh_core_adapter.c` implements it on the host's WireMap (`src/wiremap.c`) and the core's `pd_reply`, and exposes `pam_ssh_core_module(hub)`. `pam_uuid` is the host's (same signature); the terminal hub is the core's (`pam_terminal_hub.h`, the same declarations). libssh2 and mbedTLS are built by the ssh module's Makefile; Monocypher is the host's copy (identical 4.0.2 files), so the vendor archive is linked without it.

```sh
make ssh-test  SSH_DIR=../../pam-desktop-s7b-ssh/host/modules/ssh     # adapter vs 7b's stand-ins, one transcript
make ssh-asan  SSH_DIR=...                                            # the same under ASan + UBSan
make core-test CORE_DIR=../../pam-desktop-core-integration/core SSH_DIR=...   # real core: pd_reply, inbox, terminal hub
```

`make core-test` links the host, the ssh module, the core and the engine into one program, so a symbol defined twice fails there (the host's `pam_utf8_count` clashed with the engine's and is now `pam_utf8_chars`).

After the merge `SSH_DIR` defaults to `modules/ssh` and `CORE_DIR` to `../core`.

## Proof (Linux, x86_64)

| Check | Result |
|---|---|
| unit tests (`make test`, and `make asan`) | host 116, json 45, net 174, windows 212, core adapter 68 checks; 0 failures, ASan/UBSan clean |
| Rust × C fixtures (`compare.py`, all commands) | 36 613 / 36 613 identical |
| Rust × C through the core adapter (sqlite, secure, secure-interop) | 370 / 370 identical |
| ssh module through the adapter × through 7b's stand-ins (`make ssh-test`, `make ssh-asan`) | 92 / 92 lines identical, ASan/UBSan clean |
| host + ssh modules through the real core's `pd_reply`, inbox and terminal hub (`make core-test`) | 25 / 25 checks |
| newest glibc symbol of `pam-desktop-host` (`make glibc`) | GLIBC_2.34 (limit 2.35) |
| secure-storage interop with a real Secret Service | Rust → C and C → Rust |

## Windows

`make windows` builds the whole host for Windows with mingw-w64 except `dev_links.c` (Linux only): zlib 1.3.1's inflate is vendored (Windows has no zlib), TLS goes through SChannel (`curl_windows.c`, `stream_windows.c`, over Winsock), secrets through the Credential Manager (`keychain_windows.c`). `make windows-test` runs `json_test`, `windows_test`, `core_adapter_test`, `host_test` and `net_test` under Wine; `tests/windows-build.sh` does the same in a container. The `pam-desktop.exe` executable, with the core and the Win32 backend, is linked by `make windows` at the repository root.

Steps on a real Windows 10/11 x64 machine:

1. Install MSYS2, open the *MINGW64* shell, `pacman -S --needed mingw-w64-x86_64-gcc make`.
2. `cd host && make windows WINDOWS_CC=gcc WINDOWS_AR=ar` (or cross-build on Linux with `make windows` and copy `host/build-windows/*.exe`).
3. Run each `build-windows\*_test.exe` from `cmd.exe`; each ends with a `N tests, M checks, F failures` line. A failure prints the file, the line and the check.
4. Report the Windows build number (`ver`) with the summary lines.
