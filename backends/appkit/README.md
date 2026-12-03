# AppKit backend in C/Objective-C

Stage 8 of `docs/rustless-plan.md`: a port of `crates/pam-desktop-appkit` to
Objective-C with ARC that implements `include/pam_desktop_backend.h`. Each
`src/*.m` file is the Rust module of the same name, with the same function
names (`impl Foo` methods are methods of `PABFoo`; the vtable entries of
`backend.m` are the trait methods with an `appkit_` prefix).

- `include/pam_desktop_appkit.h`: `pam_desktop_appkit_run`, the vtable,
  `pam_desktop_appkit_replay`.
- `include/backend_assumed.h`: the core helpers this backend calls that
  other stages own (listed for the lead at merge time).
- `shim/core_shim.c`, `replay/{pdt,apply,core_events}.c`: copies of the
  Win32 backend's (stage 9, themselves from GTK stage 6), with origin notes.
  The shim stands in for the core helpers until the C core lands.
- `replay/main.m`: `trace_replay <trace.pdt> <capture.png> [settle-ms]
  [input-script|-] [events.pdt]`. Its Rust twin is the temporary
  `crates/pam-desktop-appkit/examples/trace_replay.rs`.

## Build (macOS 12+, Xcode command line tools)

    make PIXELS=/path/to/pixels          # universal arm64 + x86_64
    make test PIXELS=...                 # unit tests (the Rust #[test]s)
    make SAN=1 test PIXELS=...           # ASan + UBSan, host architecture
    make check CC=gcc PIXELS=...         # portable C only, any host

`PIXELS` is the C `pam-desktop-pixels` of stage 2 (`include/`, `src/`).
Floats are compiled with `-ffp-contract=off` so they round like Rust.

## Parity proof

    cargo +stable build -p pam-desktop-appkit --example trace_replay   # rustc >= 1.92
    make PIXELS=...                       # build/trace_replay, build/libnoscreen.dylib
    tools/proof.sh target/debug/examples/trace_replay build/trace_replay traces out

`tools/proof.sh` replays every trace (not the `.proxy.pdt` ones) with both
backends, captures the main window in process (the layer tree rendered into a
bitmap) and compares the PNGs and the event logs byte for byte, then the
events again with `tools/compare_events.py` (clock values masked, runs of
image-loaded/failed sorted: the decoder threads finish in any order).
`tools/inputs/<trace>.input` adds pointer input after the capture.

On a Mac without a display (the headless build VM) `NSScreen.screens` is
empty and AppKit shrinks every window it orders front to its minimum size;
`build/libnoscreen.dylib` (`replay/noscreen.m`), injected into both replays,
keeps the frames as asked. Trace asset paths point at the Linux checkout:
rewrite them to a copy of `examples/` before replaying.

Results on macOS 26.7.1 x86_64 (headless VM): PNG 27/27, events 20/27 byte
for byte and 27/27 masked (the 7 others differ only in pointer times and the
order async image decodes finish), unit tests 13/13, ASan + UBSan replay
27/27 clean, `leaks --atExit` 0 leaks on 26/27 (webview: 4 leaks of 128 bytes
inside WebKit now and then, the Rust reference shows the same).
