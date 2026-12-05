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
| Rust × C fixtures (`compare.py`, all commands) | 37 108 / 37 108 identical |
| Rust × C through the core adapter (sqlite, secure, secure-interop) | 370 / 370 identical |
| ssh module through the adapter × through 7b's stand-ins (`make ssh-test`, `make ssh-asan`) | 92 / 92 lines identical, ASan/UBSan clean |
| host + ssh modules through the real core's `pd_reply`, inbox and terminal hub (`make core-test`) | 25 / 25 checks |
| newest glibc symbol of `pam-desktop-host` (`make glibc`) | GLIBC_2.34 (limit 2.35) |
| secure-storage interop with a real Secret Service | Rust → C and C → Rust |

## The host binary, Rust × C

`pam-desktop --version` (process start to exit), same machine, 3 rounds, median. Linux: 900 runs each, peak RSS from `/usr/bin/time`. Windows: under Wine 10.7 (no Windows machine here), 3 × 20 runs, the time includes Wine's process start; RSS is the Wine process. Rust: `cargo build --release` (Linux, glibc); `x86_64-pc-windows-gnu` release with its `WebView2Loader.dll` (161 kB) beside it. C: `-O2 -flto`, stripped; `make windows`.

| Platform | Size Rust → C | Startup Rust → C | Peak RSS Rust → C |
|---|---|---|---|
| Linux x86_64 | 15.2 MB → 1.79 MB | 5.10 ms → 0.52 ms | 11.8 MiB → 2.1 MiB |
| Windows x64 (Wine) | 10.1 MB (+0.16 MB DLL) → 1.95 MB | 55–56 ms → 37–42 ms | 48 MiB → 28 MiB |

These rows are `pam-desktop-host` alone (no render backend), measured before the release flags became `-O3`. The full `pam-desktop` (core, backend and host) against the Rust 2.3.1 release is compared in [docs/parity.md](../docs/parity.md).

## Windows

The whole host builds for Windows x64 with mingw-w64 (`make windows`, all of `src/` but `dev_links.c`, which is Linux only in Rust too) into `build-windows/`: `pam-desktop-host.exe` (windowed subsystem, stripped, static, no DLL beyond the system's and the UCRT), the tests and `recorder.exe`. What each Rust dependency became:

| Rust on Windows | C |
|---|---|
| ureq + native-tls (SChannel) | `http_client.c` (resolve, connect, timeouts, redirects, error wording) over `curl_windows.c`, a small libcurl subset (HTTP/1.1 framing) on `stream_windows.c` = SChannel. Not WinHTTP: the client already does the connection itself and needs ureq's exact failures, which WinHTTP hides. Gap: no proxy. Rust's ureq takes one from `ALL_PROXY`/`HTTPS_PROXY`/`HTTP_PROXY` (on Linux the C client hands those requests to libcurl); on Windows the C client ignores them and connects directly |
| tungstenite + rustls (native roots) | `websocket_module.c` on Winsock and the same SChannel stream; the trust store is the Windows one in both |
| keyring 3.6.3 windows-native | `keychain_windows.c`: Credential Manager generic credentials, target `<account>.<service>`, UTF-16LE blob; entries written by the Rust host are read and the other way round |
| updater (`tasklist`, `Expand-Archive`, `pam-desktop-update.exe`, rename retries) | `updater.c` with the same commands through `process.c` (CreateProcessW, Rust's argument quoting, hidden windows) |
| flate2 / tar | `tar_gz.c` with zlib 1.3.1's inflate vendored (`vendor/zlib`, `Z_SOLO`) |
| `std::process`, `std::fs`, `io::Error` | `process.c`, `util.c` (UTF-8 paths through the wide API; errors as `<FormatMessageW text> (os error N)`, like Rust) |

Cross build and tests (Linux, throwaway container with mingw-w64, make, wine, xvfb-run):

```sh
docker run --rm --network none --cpus=4 --memory=4g -v "$PWD:/src:ro" IMAGE sh /src/tests/windows-build.sh
```

Under Wine 10 (Alpine container): `json_test` 45, `windows_test` 235 (Credential Manager and child processes included), `core_adapter_test` 68, `host_test` 110, `net_test` 174 checks, 0 failures (HTTP client over real sockets, redirects, uploads, timeouts, cancel, the updates module and WebSockets against local servers). `recorder.exe` replays the inputs of the pure commands of `compare.py` (json, floats, wiremap, versions, feed, apply-options, authorize, release-tag, affirmative): 36 039 / 36 039 lines identical to the Linux recorder, which equals Rust's. TLS against a real server, `apply-update` end to end and the bundle launcher were not exercised under Wine.

On a real Windows 10/11 x64 machine, copy `host/build-windows/` and run from `cmd.exe`:

1. `json_test.exe`, `windows_test.exe`, `core_adapter_test.exe`, `host_test.exe`, `net_test.exe`: each ends with `N tests, M checks, 0 failures` (the counts above). A failure prints the file, line and check.
2. `pam-desktop-host.exe --version` prints `pam-desktop 2.3.1` in the console it was started from.
3. Report `ver` and the five summary lines.

Building on Windows itself: MSYS2 *UCRT64* shell, `pacman -S --needed mingw-w64-ucrt-x86_64-gcc make`, then `make windows WINDOWS_CC=gcc WINDOWS_AR=ar`.

The `pam-desktop.exe` executable, with the core and the Win32 backend, is linked by `make windows` at the repository root (release flags: `-O3`, LTO, stripped).

## macOS

Built and tested on macOS arm64 (macos-15) and x86_64 (macos-15-intel) by
`.github/workflows/platforms.yml` on every pull request: `make test`,
`make asan`, the Keychain interop check below and the end-to-end scripts.

- `keychain_macos.c`: the generic passwords `keyring` 3.6.3 (apple-native) writes in the user domain's default keychain, service = application id, account, UTF-8 data, so the Rust host's entries are read and the other way round (`-framework Security -framework CoreFoundation`, added by the Makefile on Darwin);
- `updater.c`: `ditto` to extract, `codesign` to check the bundle, `/bin/ps -p` to wait for the parent; `process.c` with `posix_spawn` (and `posix_spawn_file_actions_addchdir_np`); sockets with `SO_NOSIGPIPE`; condition variables on `CLOCK_REALTIME` (macOS has no `pthread_condattr_setclock`); libcurl from the system (`dlopen`).
- `host_test` has an opt-in Keychain interop check (`PAM_TEST_KEYCHAIN=1`) against the `security` CLI; run it with a throwaway default keychain. `security` only looks up the items the host writes (reading their secret would wait for a password dialog: an item trusts the tool that made it).

The same by hand, on any Mac with the Command Line Tools:

```sh
make -j4 test && make -j4 asan
k=$HOME/s7-test.keychain-db; old=$(security default-keychain -d user | tr -d ' "')
security create-keychain -p s7test "$k" && security unlock-keychain -p s7test "$k" && security set-keychain-settings "$k" && security default-keychain -d user -s "$k"
PAM_TEST_KEYCHAIN=1 ./build/host_test
security default-keychain -d user -s "$old"; security delete-keychain "$k"
```
