# PAM Desktop host runtime in C

Stage 7 of [docs/rustless-plan.md](../docs/rustless-plan.md): the native host of PAM Desktop (`crates/pam-desktop-host`) in portable C11, with no Rust crate behind it. It finds or installs PHP, starts the worker, reads and verifies the manifest and bundles, and serves the host modules (`secure-storage`, `sqlite`, `websocket`, `updates`); `apply-update`, the signed updater, `.tar.gz` extraction, the HTTP client and the dev URL handlers are here too. The `ssh` module is stage 7b (`host/modules/ssh`); `adapters/ssh` plugs it into the render core next to these.

The render core and the platform backends are separate stages. Until they link with the host, `main.c` carries a weak `pam_backend_run` that says no backend is linked, so every other command works.

## Layout

| Path | What |
|---|---|
| `src/` | the host (one file per Rust module: `host.c` = `main.rs`, `updater.c` = `updater.rs`, …) |
| `src/core_adapter.c`, `src/core_assumed.h` | the host modules as the core's `pd_host_module` |
| `adapters/ssh/` | the ssh module as a `pd_host_module` (see below) |
| `adapters/core_link.c` | end to end against the real core (`make core-test`) |
| `include/pam_http.h` | the HTTP client interface the core's `pd_http` takes (the core keeps a literal copy) |
| `tests/` | unit tests (`*_test.c`), the C fixture recorder, `compare.py` (Rust × C) |
| `rust-recorder/` | the Rust side of the fixtures, built from the Rust host's sources |
| `vendor/` | SQLite, Monocypher, BearSSL (AES-GCM), Ryu, Mozilla roots; see `vendor/UPSTREAM` |

Loaded at run time, not vendored: zlib (linked), libcurl (`dlopen`) and, on Linux, libsecret (`dlopen`).

## Build and test (Linux)

```sh
make            # build/libpam_desktop_host.a and build/pam-desktop-host
make test       # unit tests and the C recorder
make asan       # the same under ASan + UBSan (build-asan/)
make glibc      # the newest glibc symbol the binary needs (must be <= 2.35)
```

Rust × C fixtures (needs the Rust recorder: `cargo build --offline --release` in `rust-recorder/`):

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

What exists for Windows today, precisely:

- **Builds and is tested with mingw-w64** (`make windows`; tests `make windows-test` under Wine, or `tests/windows-build.sh` in a container): `util.c` (UTF-8 paths through the wide Win32 API), `json.c`, `json_struct.c`, `ryu_d2d.c`, `manifest.c`, `pe.c` (PE imports and delay loads), `windows_php.c` (picking, verifying and configuring the official PHP 8.5 build of windows.php.net), `console.c` (attach to the parent console). Under Wine: `json_test.exe` 45/45 checks, `windows_test.exe` 210/210.
- **Passes a mingw-w64 syntax check (`-fsyntax-only`) but is not linked into any Windows program or test**: `windows_install.c` (download, verify, extract and move PHP into `%LOCALAPPDATA%\PAM Desktop\php\<version>`, run it once to check it, read the system certificate store), `host.c`, `main.c`, `paths.c`, `module.c`, `aes_gcm.c`, `ed25519.c`, `sqlite_module.c`, `updates_module.c`, `uri.c`, `wiremap.c`, `core_adapter.c`.
- **Does not build for Windows yet** (POSIX only): `http_client.c` (BSD sockets, libcurl through `dlopen`), `websocket_module.c` (sockets), `secure_storage.c` (`O_CLOEXEC`; and only the Linux keychain exists, `keychain_linux.c` = libsecret: no Credential Manager store, no macOS Keychain store), `updater.c`, `bundle.c`, `dev_links.c`, `runtime_install.c` (`posix_spawn`, `sys/wait.h`), `tar_gz.c` (needs zlib for mingw). So there is no `pam-desktop-host.exe` yet, and the Windows parts of `apply-update` (waiting for the parent, relaunch), WinHTTP or curl, and Credential Manager are not written in C.

Steps on a real Windows 10/11 x64 machine (from this worktree):

1. Install MSYS2, open the *MINGW64* shell, `pacman -S --needed mingw-w64-x86_64-gcc make`.
2. `cd host && make windows WINDOWS_CC=gcc WINDOWS_AR=ar` (or cross-build on Linux with `make windows` and copy `host/build-windows/*.exe`).
3. Run `build-windows\json_test.exe` and `build-windows\windows_test.exe` from `cmd.exe`: expect `4 tests, 45 checks, 0 failures` and `9 tests, 210 checks, 0 failures` (the same counts as under Wine; Linux runs 212 because two checks have POSIX variants). A failure prints the file, the line and the check.
4. Report the Windows build number (`ver`) with the two summary lines.

Not testable on Windows yet: secure storage, the HTTP client, WebSockets, updates and `apply-update` (see the list above).
