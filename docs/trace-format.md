# The `.pdt` trace format

A `.pdt` trace is the record of one run of the PAM Desktop render core. It holds what came in (backend events, worker messages, other inbox items, the clock) and what the core did (every `Backend` call with its answer, every message to the worker). The C port is proved against it in two ways:

- **Core parity.** Drive the core on the inputs of a trace. The trace it writes must be byte-identical to the recorded one. The C core's trace driver must write the same bytes as the Rust driver did (the Rust reference survives as pinned binaries, see [Parity](parity.md)).
- **Backend parity.** Replay the backend calls of a trace into a backend and capture the window. The pixels must equal the live run's capture.

Normative sources:

- `core/src/` (C ports of the Rust `trace/` module, which defined the format):
  - `trace_codec.c`: values.
  - `trace_types.c`: field order of every type.
  - `trace.c`, `core/include/pd_trace_hooks.h`: hooks and inputs.
  - `trace_backend.c`: calls.
  - `core/tools/trace_driver.c`: the driver.
- `backends/gtk/replay/`: the GTK replay; `pam_desktop_gtk_capture_window` in `backends/gtk/src/backend.c`: the capture.
- `scripts/trace/channel-proxy.php`: proxy captures.

## Lines

UTF-8, `\n`-terminated, one record per line. The first line is `PDT1`.

| Line | Meaning |
|---|---|
| `@window {WindowConfig}` | header: the main window's config |
| `@platform "linux"` | header: `linux`, `macos` or `windows` |
| `@development 0` | header: development mode (hot reload) |
| `@app-version "…"`, `@build "…"` | header: version and build of the manifest |
| `@launch-url "…"` or `-` | header: the URL the application was opened with |
| `@assets "…"` | header: the asset root (`Directories::assets`) |
| `< pump <ms>` | a drain starts; the core's clock reads `<ms>` for the whole drain |
| `< pump <ms> events` | the same, for a drain that only handles backend events (`EVENTS_ONLY`, a pump from inside the backend) |
| `< event <BackendEvent>` | the core popped this event from its `EventQueue` |
| `< inbox` | the core took a batch from its `Inbox`; the batch's items follow, one per line |
| `< worker <generation> <message>` | inbox item: a worker message: `commit x…`, `call <request> "<module>" "<method>" x…`, `call-typed <request> <operation> x…`, `error "…"`, `ready`, `idle`, or `exited <code or ->` |
| `< result <generation> <request> <status> x…` | inbox item: a module reply |
| `< reload`, `< context-menu <node> "<id>"`, `< open-url "…"` | inbox items |
| `< image-progress <key> <loaded> <total>` | inbox item |
| `< image-fetched <key> ok <ImageSource>` or `< image-fetched <key> err "…"` | inbox item |
| `< media-progress <node> <ticket> <loaded> <total>` | inbox item |
| `< media-stored <node> <ticket> ok "<path>" <size>` or `< media-stored <node> <ticket> err "…"` | inbox item |
| `< terminal <id>` | inbox item |
| `< capture` | the window was captured here (live run); a replay stops here |
| `> <method> <args…>` | a `Backend` call, arguments in trait order |
| `> <method> <args…> => <answer>` | a call that answers (`window_metrics`, `measure_text`, `text_control_metrics`, `text_index_at`, `media_position`, `window_state`, `announce`, `share`, `set_content_protection`, `screen_reader_active`, `composites_backdrop_boxes`) |
| `> worker <type> x<payload>` | a framed message to the worker: the type byte, then the payload, without the length |
| `# …` | comment; ignored. The driver writes `# divergence: …` for an input no drain asked for |

Method names are the trait's names (`snake_case`). Event names are kebab-case variant names (`pointer`, `focus-changed`, `window-focus-changed`, `frame` …), followed by the variant's fields.

## Values

Tokens are separated by one space; `{` and `[` take no space after them.

| Form | Value |
|---|---|
| `123`, `-4` | integers (any width), decimal |
| `1`, `0` | booleans |
| `#3f800000` | `f32`, bit pattern in 8 hex digits (so NaN, -0 and rounding are exact) |
| `##3ff0000000000000` | `f64`, bit pattern in 16 hex digits |
| `%rrggbbaa` | `Color`, as four bytes |
| `"…"` | string. Escapes: `\"`, `\\`, `\n`, `\t`, `\r`, and `\xHH` for other control bytes and for bytes that are not UTF-8. Paths are strings. |
| `x0a1b…` | bytes, in hex (`x` alone means empty) |
| `-` | `None` |
| `{a b c}` | a struct, fields in declaration order |
| `name` | an enum variant without data |
| `{name a b}` | an enum variant with data |
| `[a b c]` | a list or slice; arrays (`[T; N]`) too |
| `{a b}` | a tuple |

`Option<T>` is `-` or the value itself. The C writer uses the field order of `trace_types.c`, which follows the declarations of the Rust `types.rs` (the `pdt_struct!`/`pdt_enum!` lists).

## Synchronisation (how a trace is driven)

The core pulls its inputs. A recording writes each input when the core takes it:

- an event when `EventQueue::pop` returns it;
- a batch when `Inbox::take` returns a non-empty one;
- `< pump` when `Runtime::drain` starts.

So an input line sits exactly after the outputs that came before it.

The driver (`trace::driver::drive`) replays that order:

1. Parse the header, then build a `RuntimeConfig`. It has:
   - a worker that never starts;
   - no modules;
   - no HTTP client;
   - scratch data, cache and state directories;
   - the recorded asset root.
2. Start a `Runtime<TracingBackend<ScriptedBackend>>`. Each input remembers how many `>` lines preceded it in the script.
3. For each `< pump`:
   - set the frozen clock;
   - echo the line;
   - set `EVENTS_ONLY`;
   - call `drain()`.

   During the drain:
   - `pop` returns the next `< event` only once at least as many outputs were written;
   - `is_empty` answers from the same rule;
   - `take` returns the next `< inbox` batch under the same rule.

   An input never crosses a following `< pump` line.
4. `< capture` is echoed. An `< event` or `< inbox` that no drain took is reported as `# divergence` and makes the driver fail.

`ScriptedBackend` answers each answering method with the next recorded answer of that method, in order. Without a recorded answer it uses a fake:

- `window_metrics`: the size given to `open_window`, scale 1.
- `measure_text`:
  - every character is 8 px wide;
  - a line is `line_height`, or 1.25 × the first run's size;
  - it wraps at `max_width`;
  - `max_lines` caps the count;
  - the baseline is the font size.
- Everything else: `None`, `false` or `Default`.

It never calls completion closures (alerts, menus, files, clipboard, print). What they posted is in the recorded inbox.

## Hooks in the Rust core (historical)

The Rust core, now removed, carried these hooks; the C core has their counterparts in `core/src/trace.c` and `core/include/pd_trace_hooks.h`.

| Where | Hook |
|---|---|
| `runtime.rs` `Runtime::now_ms`, `ctx!` | `trace::now_ms(started)`: frozen clock while tracing |
| `runtime.rs` `Runtime::drain` | `trace::drain_started` after the re-entrancy check |
| `runtime.rs` `EventQueue::pop`, `is_empty` | `trace::pop_event`, `trace::events_pending` |
| `runtime.rs` `Inbox::take` | `trace::take_inbox` |
| `runtime.rs` | `set_events_only` (driver), `EventQueue::take_all` (GTK replay) |
| `runtime.rs` `spawn_worker` | a detached `Worker` when driving |
| `worker.rs` | `child: Option<Child>`, `Worker::detached`, `send` calls `trace::worker_message` |
| `lib.rs` | `pub mod trace` |
| `pam-desktop-gtk/src/backend.rs` `run` | `PAM_DESKTOP_TRACE` wraps the backend in `TracingBackend`. The runtime slot is `Rc<dyn Any>`. `prepare_display` is split out. Adds `GtkBackend::capture_window`. |
| `pam-desktop-gtk/src/trace.rs` | recording, capture and `replay` |

When no trace is active, every hook is one relaxed atomic load.

## Recording a live run (GTK, under Xvfb)

`pam-desktop` records a live run on GTK when `PAM_DESKTOP_TRACE` names a file (`backends/gtk/src/backend.c`, through `pd_trace_record_to` and `pd_tracing_backend`). The 2.3.1 release of the Rust host was built without this harness; the Rust references of the corpus come from `trace_driver` (see [Parity](parity.md)).

```sh
env -u WAYLAND_DISPLAY \
  PAM_DESKTOP_TRACE=run.pdt \
  PAM_DESKTOP_TRACE_CAPTURE=live.png \
  PAM_DESKTOP_TRACE_CAPTURE_AFTER=5000 \
  PAM_DESKTOP_WINDOW=800x600 \
  xvfb-run -a -s "-screen 0 1280x800x24" build/pam-desktop run examples/counter
```

`PAM_DESKTOP_TRACE_CAPTURE` makes the run do three things after `PAM_DESKTOP_TRACE_CAPTURE_AFTER` ms (3000 by default):

1. Render the window content in the process (`GtkWidget` → `GskRenderer::render_texture`, without decorations).
2. Write `< capture`.
3. Quit.

Input can be sent with `xdotool` (click, type) while the run lasts.

## Driving and replaying

```sh
make -C core                                     # core/build/trace_driver
make -C backends/gtk replay                      # backends/gtk/build/pam-desktop-gtk-replay
core/build/trace_driver run.pdt driven.pdt
cmp run.pdt driven.pdt                           # must be identical
xvfb-run -a backends/gtk/build/pam-desktop-gtk-replay run.pdt replay.png 1500
# live.png and replay.png must be pixel-identical
```

`make corpus CORPUS=dir` runs the driver over a whole corpus (`scripts/trace/corpus.sh`). The Rust driver and replay are pinned binaries ([Parity](parity.md)).

The replay works as follows:

- It applies the `>` calls in order, up to `< capture`.
- It waits on the main loop at an `< event image-loaded|image-failed <key>` line until its own backend has decoded that image.
- It skips `request_frame`, `schedule_wake`, the dialogs, the clipboard read and `quit`.
- It then lets GTK settle and captures the window.

## Proxy captures (real PHP, any host)

`scripts/trace/channel-proxy.php` stands between the host and PHP:

```sh
PAM_DESKTOP_PHP=scripts/trace/channel-proxy.php PAM_TRACE_PHP="pam exec" \
PAM_TRACE_PROXY_LOG=app.pdt pam-desktop run examples/trello
```

What it writes:

- Worker → host frames become a script: `< pump <ms>`, `< inbox`, then `< worker 1 …`.
- Host → worker frames become `# > worker` comments.
- The header comes from the manifest and from `PAM_DESKTOP_WINDOW` / `PAM_BOOT_METRICS`.
- A later worker of a development session writes `app-2.pdt` and so on.

Such a script drives the core without a backend. It carries the application's real commits with no interaction timing, and it serves as an engine golden. It does not reproduce the outputs of a live run (it has no backend events).

## Known limits

- A recording holds the outputs of one UI thread. Other windows share that thread, so they are included.
- The answers of the GTK backend are recorded. The driver does not check them against the C backend; backend parity is checked by pixels.
- `ImageSource` bytes are written in full (`load_image`), so traces of image-heavy apps are large.
- Timers inside GTK (animations GTK runs itself, the caret blink) are not in the trace. Captures are taken after they settle.
