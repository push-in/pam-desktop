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

    cargo build --offline -p pam-desktop-appkit --example trace_replay
    for t in traces/*.pdt; do  # not the .proxy.pdt ones
      target/debug/examples/trace_replay $t rust.png 1500 - rust.events
      build/trace_replay                 $t c.png    1500 - c.events
      cmp rust.png c.png && cmp rust.events c.events
    done

Both replays need a WindowServer connection (a logged-in GUI session).
