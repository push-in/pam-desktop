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

## The C host against Rust 2.3.1 (Linux, GTK 4.6)

`build/pam-desktop` (`-O3`, LTO, stripped) against the 2.3.1 release binary,
same machine, under Xvfb with a private D-Bus and no portal, each run in a
fresh state directory and a 3 GB memory cgroup, C and Rust alternating, after
one warm-up run of each. Medians of 7 runs (vscode and terminal: 15).

- *first frame*: exec to the first mapped top-level window wider than 200 px
  (polled every 2 ms through Xlib).
- *content*: exec to exit of a script that waits for the app's first text
  (the script polls every 50 ms, so this moves in 50 ms steps).
- *idle RSS*: VmRSS of the host after the content, then 6 s idle (median of
  the last 3 s); *+PHP* adds the worker.
- *CPU*: user + system time of the host (and with the worker) over the app's
  `tests/e2e.json` (terminal and counter: content plus 3 s).

| App | First frame ms | Content ms | Idle RSS MB | Idle RSS +PHP MB | CPU host s | CPU +PHP s |
| --- | --- | --- | --- | --- | --- | --- |
| slack | **445** / 539 | **498** / 596 | **224** / 230 | **284** / 291 | **0.93** / 1.13 | **1.16** / 1.35 |
| spotify | **399** / 484 | **451** / 537 | **228** / 230 | **284** / 286 | **0.94** / 1.10 | **1.11** / 1.26 |
| trello | **371** / 438 | **442** / 490 | **227** / 234 | **283** / 290 | **0.74** / 0.79 | **0.94** / 0.96 |
| vscode | **515** / 593 | **641** / 696 | **226** / 234 | **294** / 302 | **0.95** / 1.03 | **1.30** / 1.39 |
| terminal | **175** / 206 | **428** / 451 | **204** / 208 | **255** / 259 | **0.27** / 0.28 | **0.378** / 0.385 |
| counter | **216** / 254 | **451** / 457 | **194** / 198 | **245** / 250 | **0.22** / 0.28 | **0.34** / 0.40 |

C / Rust; bold is the lower. The terminal's CPU depends on the SSH server
container as well: one 15-run series taken while the machine was shared
had a slow mode (+50 ms, +0.08 s) in about half of the C runs and a quarter
of the Rust ones; 20 runs of each start mode on a quiet machine, and the
series above, have none.

What moved vscode, whose content and CPU had tied: the host started PHP only
once the window existed, and PHP (interpreter, extensions, framework) takes
about as long to start as the toolkit takes to open the window. The worker
now starts before the toolkit and receives the window's boot environment over
the channel (`PAM_BOOT_DEFERRED`, message 0x07). And GTK set `LC_NUMERIC`
from the environment, so under pt_BR the C host sent
`{"width":1,40,...}` to PHP; numbers are formatted as Rust does again. On the
bridge itself there was little to cut: before the vscode content the worker
writes three times (the first tree and its calls, 188 KB in one write; a
69-byte call; a 54 KB patch once the explorer list reports its layout) and
the host sends a few small events. PHP's boot is class loading (184 classes
from the OPcache file cache, which the host already enables), and the 360 ms
between the first tree and that layout event are the host's, mostly
Fontconfig font sorting for 61 font descriptions (82 for Rust).

| Artifact | C | Rust 2.3.1 |
| --- | --- | --- |
| Linux x86_64 binary | **4.81 MB** | 15.23 MB |
| Linux x86_64 archive (`.tar.gz`) | **2.42 MB** | 6.96 MB |
| Windows x64 binary | **4.96 MB** | 9.58 MB |
| Windows x64 archive | **2.57 MB** | 4.58 MB |

The archives have the same layout (`pam-desktop-<version>-<target>/` with
`bin/pam-desktop[.exe]`, `LICENSE` and `NOTICE`). The Windows binary needs no
`WebView2Loader.dll`, like the Rust one.

Fixed on the way, because they made a row lose: libcurl and its TLS stack
were loaded at startup (6.5 MB of idle RSS; now with the first request), and
the SQLite and secure storage modules freed their state under a queued job
at exit (trello crashed in 3 of 30 runs).
