# Backend ABI (`include/pam_desktop_backend.h`)

The C contract between the render core and a platform backend, written for
the port of PAM Desktop to C (`docs/rustless-plan.md`, stages 5, 6, 8, 9). It
was a one-to-one translation of the Rust `crates/pam-desktop-ui/src/backend.rs`:
the `Backend` trait (62 methods; the plan's "57" predates five later
additions) became `pam_desktop_backend_vtable`, `BackendEvent` (32 variants)
became `pam_desktop_backend_event`, and the value types the methods take (from
`style.rs`, `text.rs`, `shell.rs`, `accessibility.rs`, `printing.rs`,
`geometry.rs`, `color.rs`) became plain structs. The Rust sources have since
been removed; the pinned Rust reference binaries used to compare the two are
described in [Parity](parity.md). The Rust names below are that provenance.

## Shape

- A backend is `pam_desktop_backend { const vtable *vtable; void *self; }`.
  Every method takes `self` first. The vtable starts with `abi_version`
  (`PAM_DESKTOP_BACKEND_ABI_VERSION`) and `size` (`sizeof` the vtable), then
  the methods in the trait's order.
- Methods with a default in Rust may be NULL; the core then does what the
  default does (each is documented in the header: mostly "nothing" or
  `false`; `print_document` reports "Native printing is unavailable on this
  backend"). The other methods are required.
- Return values: booleans and enums are returned; structs are written to an
  `out` pointer (`window_metrics`, `window_state`, `measure_text`);
  `Option<T>` results are `bool` + `out` (`text_index_at`, `media_position`,
  `text_control_metrics`).
- Rust closures (`Box<dyn FnOnce>`) are a function pointer + `void *context`,
  called exactly once, possibly before the method returns (as
  `RecordingBackend` does). `print_document`'s completion may come from any
  thread; the others on the UI thread.

## Values

- Strings are `pam_desktop_str { ptr, len }`: never NULL, always
  NUL-terminated, `len` without the NUL. Text is UTF-8. Paths are the
  platform's bytes (Linux may hand non-UTF-8 names).
- Lists are `pointer + count`; `pam_desktop_str_list` for lists of strings;
  menus are trees of `pam_desktop_menu_node` (`children` + `child_count`).
- `Option<T>`: `bool has_x` + `x` for values, NULL for a borrowed aggregate
  (`set_text`, `set_image`, `set_accessibility`, `set_tray`, `set_tooltip`,
  `Decoration::border_gradient`, an event's notification `action`), and an
  `int8_t` tristate `PAM_DESKTOP_UNSET` / 0 / 1 for `Option<bool>` and for
  optional enums (`Accessibility::checked`, menu `role`, `set_appearance`).
- Rust enums with data are a `kind` enum plus fields (or a union for
  `DrawCommand` and the event); enum values follow the Rust declaration
  order starting at 0, so a `.pdt` trace and a Rust `Debug` dump name the
  same variant.
- Colors are straight-alpha RGBA bytes; geometry is `float` in logical
  units, as in Rust (`f32`); media and print positions are `double`.

## Ownership and threads

- Everything runs on the UI thread except where noted.
- Arguments are borrowed for the duration of the call: a backend copies what
  it keeps (strings, lists, decorations). The one owned value is the
  `pam_desktop_bytes` of `load_image` (Rust moves an `Arc<[u8]>`): the
  backend calls `release(owner)` exactly once, from any thread, when it no
  longer needs the bytes.
- Events are borrowed by the core for the duration of
  `pam_desktop_event_queue_push(_deferred)`: the core copies what it keeps.
  Work finished on another thread (image decoding) is posted to the UI
  thread with the toolkit's own mechanism and pushed there, as today.

## Core services

Declared at the end of the header and implemented by the C core (stage 5b):
the event queue (`pam_desktop_event_queue_new/push/push_deferred/free`),
`pam_desktop_pump()`, and the runtime lifecycle a backend's `run` uses:

```c
pam_desktop_event_queue *events = pam_desktop_event_queue_new();
my_backend *self = my_backend_new(app, events);
pam_desktop_runtime *runtime = pam_desktop_runtime_start(
    (pam_desktop_backend){ &MY_VTABLE, self }, events, config,
    my_waker /* g_idle_add_full(G_PRIORITY_DEFAULT, pump) */, NULL,
    error, sizeof error);
/* … toolkit main loop … */
pam_desktop_runtime_free(runtime);
```

`pam_desktop_runtime_config` is opaque here (it is the host's
`RuntimeConfig`, stage 7); `run` reads only `launch_url` and
`single_instance` from it.

Stage 5b finalized these services without changing a declaration of the
header (`core/src/runtime.c`). What they guarantee:

- `pam_desktop_event_queue_push` and `_push_deferred` deep-copy the event
  (strings and lists included): the backend may free or reuse its own
  event as soon as the call returns. Both are UI-thread only.
- `pam_desktop_event_queue_push` drains the installed runtime's backend
  events at once (the inbox, i.e. worker frames and module results, waits
  for the pump the waker scheduled), exactly like `EventQueue::push`.
- `pam_desktop_pump()` drains the runtime installed on the calling thread
  and does nothing when none is (or while that runtime is draining: the
  drain in progress picks the new work up).
- `pam_desktop_runtime_start` takes `config` in every case (also on
  failure), creates the inbox around `waker`, which may be called from any
  thread and must never pump in place, and installs the pump on the
  calling thread. On failure it returns NULL after the backend already saw
  `set_asset_root`, `open_window`, `window_metrics`, `set_appearance` and
  `composites_backdrop_boxes`, as the Rust `Runtime::new` does.
- `pam_desktop_runtime_free` uninstalls the pump, stops the worker (closes
  its stdin, waits up to 500 ms, then kills it) and frees everything.
- The configuration is built with `pd_runtime_config_new` /
  `pd_runtime_config_free` of `core/include/pd_runtime.h` (the host's side,
  stage 7).

Header changes by stage 5b: none.

Helpers that backends call on core values today
(`Gradient::line/radii/color_at`, `TextBlock::spacers/spacer_map`,
`InlineBox::leading/trailing`, `Shadow::bounds`, `Accelerator::matches`,
`backdrop::{composite, backdrop_fill, skia_over}`,
`webview::navigation_allowed`, `font_family::families`,
`SCROLLBAR_GUTTER_THIN`) are not part of this header: they belong to the C
core headers of stages 5a, 5e and 5f and to the engine header.

## Proof

`.pdt` traces (`docs/trace-format.md`) write one line per call of this
vtable, with every field of every argument, so a C backend and the Rust
backend can be driven by the same trace.
A backend is checked by replaying a recorded trace into it (the `>` lines,
in order, up to `< capture`) and comparing its window capture with the
live run's, pixel for pixel (`trace_replay` does this for GTK; the C GTK
backend of stage 6 needs the same entry point: apply calls, capture the
main window content to PNG).
