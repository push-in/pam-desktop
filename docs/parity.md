# Parity with the Rust host

PAM Desktop's host was written in Rust up to release 2.3.1 and is C11 since.
Every stage of the port was proved byte for byte against the Rust code it
replaced (see [rustless-plan.md](rustless-plan.md)). The Rust sources are
gone from this repository; what remains of them is a **pinned set of built
binaries**, kept outside the repository, that the parity harnesses take as
arguments. Nothing in CI needs them: they are only for re-running a parity
proof after a change to the C code that should not change behaviour.

## The pinned reference set

Two directories, each with a `SHA256SUMS` file (check it before use:
`sha256sum -c SHA256SUMS`):

- `release-2.3.1/`: the six archives of the last Rust release, as published
  on GitHub (`pam-desktop-2.3.1-<target>.tar.gz` and their `.sha256`). These
  are the hosts the real-application comparisons run against.
- `harness-33c43cd/`: the harness binaries, built for x86_64 Linux from
  commit `33c43cd`, the last commit with the Rust sources (its `SOURCE` file
  says so). Recorders are release builds; `ssh_parity_driver` and `s4_dump`
  are the test executables the old instructions produced.

| Binary | What it is | Used by |
| --- | --- | --- |
| `trace_driver` | the Rust core's trace driver | `scripts/trace/corpus.sh` references (`<trace>.rust.pdt`), docs/trace-format.md |
| `gtk_trace_replay` | the Rust GTK backend's trace replay | the GTK pixel proof, against `make -C backends/gtk replay` |
| `win32_trace_replay.exe` | the Rust Win32 backend's trace replay (x86_64, mingw) | the Win32 proof (backends/win32/README.md), against `backends/win32/build/trace_replay.exe` |
| `pam-desktop-core-recorder` | scene, presenters, media, controllers | `core/tests/parity/run.sh`, `run_presenters.sh`, `run_media.sh`, `run_controllers.sh` (first argument) |
| `pam-desktop-text-recorder` | text input and editing | `core/tests/text/run_parity.sh` (second argument) |
| `pam-desktop-terminal-recorder` | the terminal emulator | `core/tests/terminal/compare.py`, `tools/fuzz_diff.py`, `tools/stock_diff.py` (first argument) |
| `terminals` | the terminal controller | `core/tests/terminal/tools/controller_diff.py` (first argument) |
| `pam-desktop-modules-recorder` | the core modules (files, http, images, ...) | `core/tests/modules/run.sh` (second argument) |
| `pam-desktop-chrome-recorder` | window chrome, menus, dialogs | `core/tests/chrome/run.sh` (second argument) |
| `pam-host-recorder` | the host runtime (manifest, paths, updates, secure storage, sqlite, websocket, ...) | `host/tests/compare.py` (first argument), `host/tests/keychain_interop.sh` |
| `ssh_parity_driver` | the Rust ssh module; run as `ssh_parity_driver parity_driver --ignored --exact ssh::tests::parity_driver` | `host/modules/ssh/tests/parity.py` (after the second `--`) |
| `s4_dump` | the packager's private helpers; run as `s4_dump s4_dump --nocapture` with the `S4_DUMP_*` variables | `packages/desktop/tests/tooling/cross_check.php` |
| `engine_driver_rust_desktop` | the engine goldens' reference driver | the engine is pam-native's (`engine/UPSTREAM`); its goldens run there |
| `gen_unicode`, `gen_upper_table` | the generators of `core/src/unicode_tables.inc` and `backends/win32/src/upper_table.h` (Rust's own Unicode tables) | regenerate those tables only when moving to a newer Unicode version |

The AppKit trace replay of the Rust backend is a macOS binary; it was built
on the Mac build machine from the same commit (`backends/appkit/README.md`
describes the proof).

The trace corpus (28 traces, with the Rust references recorded by
`trace_driver`) holds traces recorded from real applications, with local
paths and a throwaway test key, so it is kept next to the reference set, not
in the repository. `make corpus CORPUS=<dir>` replays it with the C driver
(`REF=<dir>` when the `.rust.pdt` files are elsewhere).

## Running the Rust binaries safely

Every Rust reference run gets a hard memory cap (one recorder once reached
20 GB in seconds on a malformed case). Use a cgroup:
`systemd-run --user --scope --quiet --collect -p MemoryMax=2G -p MemorySwapMax=0 <binary>`.
An address-space cap (`prlimit --as`) is only safe for single-threaded tools:
glibc reserves 64 MB of address space per thread arena, so under a 2 GB cap
the modules recorder silently drops replies (7 of 1203 cases differ) and
GTK/cairo runs out of memory in both hosts. The Python harnesses already cap
the binaries they start. Never cap sanitizer builds of the C side with
`prlimit --as`: AddressSanitizer reserves far more address space than it
uses.

## Re-recording a reference

A reference never changes for a given commit: if the C side must change on
purpose, record the new expectation from the C side and say so in the
commit. To build a reference binary again, check out `33c43cd` in a scratch
directory and follow the instructions of that commit.
