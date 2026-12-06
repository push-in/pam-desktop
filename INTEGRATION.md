# C render core: integration notes

What the final pam-desktop assembly (host binary + GTK/AppKit/Win32 backends)
links against. The core is the C port of the former Rust UI crate (stages
5a-5h); behaviour and trace output are byte-identical to the pinned Rust
reference on the 56-trace corpus (see [docs/parity.md](docs/parity.md)).

## Build

```sh
make -C core -j4 BUILD=<dir>            # engine/ (vendored, engine/UPSTREAM) and pixels/ by default
# ENGINE_DIR=<dir> and PIXELS_DIR=<dir> point at other copies
```

Outputs:

- `<dir>/libpam_desktop_core.a`: the whole core, including `pixels.c` and the
  vendored libvterm (`core/vendor/libvterm`, built with its own C99 flags).
- `<dir>/engine/libpam_desktop_engine.a`: the layout engine, built from
  `ENGINE_DIR` by the same Makefile.
- `<dir>/trace_driver`: replays a `.pdt` trace through the core (parity tool).

Link order: `libpam_desktop_core.a libpam_desktop_engine.a -lm -lpthread`.
Compile flags that matter for parity: `-std=c11 -ffp-contract=off
-fno-fast-math -D_GNU_SOURCE`. Include paths: `core/include`, `include`
(for `pam_desktop_backend.h`), `ENGINE_DIR/include`, `PIXELS_DIR/include`,
`core/vendor/libvterm/include`.

Release build: the top-level `make` (`-O3`, LTO, stripped; the Rust host
shipped with `opt-level=3` and fat LTO) builds this core with the release
flags; `make DEBUG=1` is the debug build. The 56-trace corpus is byte-identical at
`-O2` and at `-O3 -flto`; never add `-ffast-math` or allow FP contraction.

Windows (mingw-w64): `make CC=x86_64-w64-mingw32-gcc AR=x86_64-w64-mingw32-ar
EXE=.exe LDFLAGS=-static`; `src/platform_win32.c` replaces
`platform_posix.c` by `#ifdef`, nothing to select by hand.

Tests: `make test` (unit, runtime, text, terminal), `make asan` (all of them
plus the parity drivers under ASan + UBSan + LSan), `make parity` (C side of
the parity harnesses under `core/tests/*/`, whose Rust side is the pinned
reference set).

## Backend side (`include/pam_desktop_backend.h`)

A backend implements the `pam_desktop_backend` vtable (57 methods, the Rust
`Backend` trait) and calls back into the core through:

| Function | Use |
|---|---|
| `pam_desktop_event_queue_new/free` | the UI thread's event queue |
| `pam_desktop_event_queue_push` | report an event; drains unless already draining |
| `pam_desktop_event_queue_push_deferred` | queue without draining |
| `pam_desktop_pump()` | drain the runtime of the UI thread (re-entrant safe) |
| `pam_desktop_runtime_start(backend, events, config, waker, ctx, err, cap)` | open the main window, spawn the PHP worker, install the pump; consumes `config` |
| `pam_desktop_runtime_finished` / `pam_desktop_runtime_free` | quit check / teardown after the main loop |
| `pam_desktop_runtime_config_launch_url` / `_single_instance` | what `run` reads before starting |

The `waker` must schedule `pam_desktop_pump()` on the UI thread at idle
priority and never call it in place (GTK: `g_idle_add_full`, AppKit: main
queue async, Win32: `PostMessage` to the message window). It is called from
any thread.

Backend helpers (`core/include/pd_backend_helpers.h`, `pd_i18n.h`): colour
lerp/alpha, radii, gradient line/radii/colour, shadow bounds, backdrop
composite, inline boxes and text spacers, `pam_desktop_i18n_text`,
`pam_desktop_i18n_menu_label`. These are the exact signatures the GTK
backend declared in its `backend_assumed.h`; delete that shim and include
these headers.

## Host side (stage 7)

`core/include/pd_runtime.h` is what the host fills:

- `pd_runtime_config_new()` then set the `pam_desktop_runtime_config`
  fields: `worker` (`pd_worker_command_init(program, entry)` + arguments and
  environment), `window`, `platform` ("linux"/"macos"/"windows", static),
  `development` + `watch`, `directories` (data/cache/state/assets),
  `app_version`, `build_number`, `launch_url`, `single_instance`,
  `script` (`PAM_DESKTOP_SCRIPT`), the host's extra modules
  (`module_names`/`modules`, each a `pd_host_module` with
  `call/reset/free`), and `http`.
- `http` is a `pd_http { client, body_read, response_free }`: the host sets
  `client = pam_http_client_new()`, `body_read = pam_http_body_read`,
  `response_free = pam_http_response_free` (stage 7's `pam_http.h`; the
  core keeps a literal copy of that header as the interface and never links
  the host). `client == NULL` makes network features fail cleanly.
- Every pointer field is malloc-owned; `pd_set_string` helps.
  `pam_desktop_runtime_start` (or `pd_runtime_new`) consumes the config.
- The runtime registers the core's own modules itself (`pd_core_modules_create`:
  timers, storage, device, permissions, linking, cache, background, toast;
  then files, http, image); host modules are registered after them, as in
  Rust.
- Module replies: `pd_reply_send/done/map/failure/failuref/drop`, from any
  thread; results go through the runtime inbox (`pd_inbox_post`).

Terminal hub (`core/include/pam_terminal_hub.h`): implemented by the core
(`src/terminal_hub.c`). The ssh module (stage 7b) registers a channel with
`pam_terminal_hub_register(pam_terminal_hub_shared(), id, vtable)`, pushes
output with `pam_terminal_channel_output` and releases it with
`pam_terminal_channel_release`. It is a drop-in for 7b's
`pam_terminal_hub_assumed.h` (delete that file).

Platform layer (`pd_platform.h`, `pd_thread.h`): child processes, pipes,
atomic file replace, temp dirs and threads for POSIX and Win32; the worker
(`pd_worker.h`) and the files/media modules use it.

## Tracing

`PAM_DESKTOP_TRACE=<file>` records a `.pdt` of every backend call and event
(`pd_trace.h`, `pd_trace_hooks.h`); `trace_driver <in.pdt> <out.pdt>` replays
one without a window. Parity check:
`DRIVER=<dir>/trace_driver .scratch/desktop-traces/s5b/corpus_c.sh`.

## What is not in the core

- No GTK/AppKit/Win32 code: the backends own all native UI.
- No HTTP/TLS stack, keyring, sqlite, websocket, updates: stage 7 host.
- No ssh: stage 7b, through the terminal hub above.
