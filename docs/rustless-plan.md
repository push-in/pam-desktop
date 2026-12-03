# PAM Desktop without Rust

> **Status: complete.** Stage 10 is done: the Rust sources (`crates/`,
> the Cargo and toolchain files, the Rust recorders) were removed, and CI and
> the release workflow build and test the C host. This page is kept as the
> historical plan and record of the port. Build and test instructions live in
> [Development](development.md); comparing with the old Rust host is
> described in [Parity](parity.md).

Status: plan (branch `norust/plan`). Nothing is ported yet. This document is
the plan and, once work starts, the running record of the port.

Goal: remove the eight Rust crates from pam-desktop and keep the product
identical: the same channel bytes between PHP and the host, the same layout
frames, the same calls into the platform toolkits (so the same pixels), the
same files on disk (storage, secure storage, update state, bundles), the same
CLI contract of `vendor/bin/pam-desktop`, and equal or better speed, memory and
binary size.

Direction, as for pam-native: C for what must be native (engine, wire format,
render core, platform hosts: GTK 4 through its C API, Win32 in C, AppKit in
Objective-C), PHP for tooling and the CLI. The PHP side of the product does
not change: it talks to the host only through pipes and never through FFI.

## 1. What each crate does

Line counts are `wc -l` of the `.rs` files; "code" is everything before the
first `#[cfg(test)]` module of each file.

| Crate | Lines (code + tests) | Role |
|---|---|---|
| `pam-desktop-wire` | 2,807 (2,413 + 394) | The binary formats: tree frames (`PNT1`), patch frames (`PNP1`), mutation batches (`PNB1`), node kinds (1..=32, `Terminal` = 32 is desktop only), property keys (core 1..=543, extension 1001..=1011, desktop 2001..=2052), events (desktop up to 2011), values, limits (16 MiB frame, 100k nodes, depth 512, 128 props, 1 MiB value), validation, `Layout::layout_units` (snap to the 1/64 px LayoutUnit grid). A fork of `pam-native-protocol` (section 6). |
| `pam-desktop-engine` | 22,922 (≈ 11.0k code reached + 1.1k unreached + 10.8k tests and examples) | Decodes PHP frames, keeps the retained tree, diffs it into mutations, lays it out (`layout.rs` 5.8k code, plus `inline.rs` CSS inline formatting contexts and `table.rs` CSS tables), automatic safe area, modal/sheet surfaces and per-window surface sizes, host text measurement with a cache, `asset://` font metrics via `ttf-parser`, incremental relayout of dirty subtrees, stats. A fork of `pam-native-engine` (section 6). `fiber`, `reactive`, `scheduler`, `transaction`, `ui_language`, `virtualization` are reached by nothing outside the crate and are not ported. |
| `pam-desktop-ui` | 46,017 (37.7k + 8.3k) | The platform-neutral render core: the PHP worker process and its channel (`worker.rs`), the runtime loop (`runtime.rs`), the retained scene and styles, presenters (modal, navigation, tabs, header), input, gestures, scrolling, motion and animation, text inputs and formatting, selection, images, media, web views, drawing/canvas, backdrops, terminal emulation (`terminal.rs` on `alacritty_terminal`), accessibility, toasts, error overlay, inspector, i18n, the test driver (`PAM_DESKTOP_SCRIPT`), the frame dump (`PAM_DESKTOP_DUMP_FRAMES`), the `Backend` trait (57 methods) and the core modules PHP calls (`files`, `http`, `image`, `storage`, `timers`, `device`, `permissions`, `linking`, `background`, `toast`, probes, the long-poll channel, terminal routing). `testing.rs` holds `RecordingBackend` and `Harness`. |
| `pam-desktop-host` | 20,161 (14.6k + 5.6k) | The `pam-desktop` binary: `init`, `dev`, `run`, `build`, `update-key`, `publish-update`, the private `apply-update`, `--version`; finding or installing PHP (PAM runtime on Linux/macOS, windows.php.net build on Windows); the manifest `pam-desktop.json`; bundles and their integrity manifest; the packager (deb, rpm, AppImage, tar.gz, dmg, pkg, zip, msi, msix, portable); signed updates; host modules `secure-storage`, `sqlite`, `ssh`, `updates`, `websocket`; the HTTP client; Linux dev URL handlers; Windows console and launcher icons (PE resources). |
| `pam-desktop-gtk` | 14,153 (12.5k + 1.7k) | Linux backend on GTK 4 (4.6 baseline, newer entry points through `dlsym`): `PamView` (a `GtkWidget` subclass painting with GSK and Pango), `GtkScrolledWindow`, `GtkText`/`GtkTextView`, GStreamer media, WebKitGTK 6 loaded with `dlopen`, Chromium-like glyph rendering (`glyphs.rs` + `aaa.rs`, Skia's analytic AA filler), a raster cache for the Cairo renderer, tray (StatusNotifierItem over D-Bus), X11 global hotkeys, printing, sharing, accessibility. |
| `pam-desktop-appkit` | 13,484 (13.2k + 0.3k) | macOS backend: layer-backed `NSView`s painted with Core Graphics/TextKit, `NSScrollView`, `NSTextField`/`NSTextView`, AVFoundation/AVKit, `WKWebView`, Core Image backdrops, Metal, status item, user notifications, printing, sharing, accessibility, and `PAM_DESKTOP_CAPTURE` (in-process PNG of a window). |
| `pam-desktop-win32` | 19,862 (19.6k + 0.25k) | Windows backend (10 1809+ and 11): one top-level window per `WindowId` drawn whole with Direct2D 1.1 (device context) and DirectWrite on a DXGI flip-model swap chain over D3D11; views are plain structs, only text inputs (RichEdit) and web views (WebView2) are child windows; Media Foundation, WIC, SVG, OLE drag and drop, UI Automation, WinRT toasts and sharing, printing (XPS). |
| `pam-desktop-pixels` | 498 (498 + 0) | Chromium/Skia 8-bit CPU compositing of `backdrop-filter: blur()` boxes, their fill and the box shadows over them. Integer arithmetic only. |

Total: 139.9k lines, ≈ 111k of them code.

## 2. Process model: how PHP talks to the host

Unchanged by the port. Two processes (`docs/architecture.md`):

- The host (`pam-desktop`) opens the first window and starts the worker:
  `<php> packages/desktop/bin/pam-desktop-worker <entry script>`, where `<php>`
  is `PAM_DESKTOP_PHP`, `pam exec` (through `pam-run`), `php`, or a runtime it
  installs after asking.
- Channel on the worker's stdin/stdout, framed `u32 length (LE) · u8 type ·
  payload`, at most 64 MiB. Worker → host: Commit (`PNT1`/`PNP1`), Call
  (module by name), Call typed (operation number), Error (`PAMERR1` + JSON or
  text), Ready, Idle. Host → worker: Event, Module result, Flush, Resync,
  Shutdown, Checkpoint. Payloads of events and calls are `WireMap`s.
- Host threads: the UI thread (the toolkit's main loop), a worker reader, a
  bounded module worker pool, timers, the file watcher (hot reload), probes,
  image decoding, WebSocket and SSH threads (SSH runs a tokio runtime only
  while a session is open). Results come back to the UI thread through the
  backend's wake (`schedule_wake`, `request_frame`).
- A production host quits when the worker exits; a development host keeps the
  last frame and restarts the worker on the next source change.

In C the same model uses `posix_spawn`/`CreateProcessW`, pthreads or Win32
threads with condition variables, and the toolkit's own cross-thread post
(`g_main_context_invoke`, `CFRunLoopPerformBlock`/`dispatch_async` on the main
queue, `PostMessageW`).

`packages/desktop/src/Protocol.php` is an independent PHP encoder of the same
formats; it is a consumer of the tables, not of the crates.

## 3. Build, ship and CLI integration

### PHP launcher and the pam CLI
- `packages/desktop/composer.json` registers the PAM command `desktop` →
  `bin/pam-desktop` (`extra.pam.commands`). `pam desktop <args>` runs it;
  `pam dev` in a Desktop project runs `desktop dev .`; `pam init --template
  desktop` runs `pam desktop init` (pam `src/commands.rs`, `src/main.rs`).
- `bin/pam-desktop` (PHP, `HOST_VERSION = '2.3.1'`) handles `check` in PHP and
  otherwise downloads `pam-desktop-<version>-<target>.tar.gz` from the GitHub
  release, checks its `.sha256`, caches it (keeps two versions) and
  `pcntl_exec`s it (`proc_open` on Windows). `PAM_DESKTOP_HOST` points at a
  local binary instead.
- Targets: `x86_64`/`aarch64` × `unknown-linux-gnu`, `apple-darwin`,
  `pc-windows-msvc`.

### CI and release
- `ci.yml`: Linux (ubuntu-24.04: fmt, clippy, `cargo test --workspace`,
  `--no-default-features` check, PHP package tests, the counter example opens a
  window under Xvfb, PHP packages, e2e of the four clones, reproducible host
  archive); Linux GTK 4.6 / glibc 2.35 (ubuntu-22.04: gtk tests under xvfb,
  `check-glibc.sh`); macOS (macos-15) and Windows (windows-2025): clippy, tests,
  build, PHP tests, e2e.
- `release.yml` (tag `vX.Y.Z`): checks the tag against `Cargo.toml` and the
  launcher's `HOST_VERSION`, builds `cargo build --release -p
  pam-desktop-host --target …` on six runners (Linux on ubuntu-22.04 for
  glibc 2.35), `scripts/package-host.sh` packs the archive reproducibly
  (`SOURCE_DATE_EPOCH`), attests and publishes it.
- Scripts: `package-host.sh`, `check-glibc.sh`, `e2e-setup.sh`, `e2e.sh`,
  `shot.sh`, `visual.sh`, `test-host-cache.sh`, `parity/` (Chromium DOM rect
  comparison), `Dockerfile.linux-dev`.
- Release profile: `lto = "fat"`, `codegen-units = 1`, `panic = "abort"`,
  stripped; `pam-desktop-pixels` optimised in dev too.

After the port the launcher contract stays: same archive names, same
`.sha256`, same binary name. `release.yml` builds the C host with CMake.

## 4. Surfaces (exact)

- Engine: the crate has a C ABI behind the `ffi` feature (`pam_desktop_engine_*`,
  21 functions, a rename of `pam_native_engine_*`), but no crate enables it:
  `pam-desktop-ui` uses the Rust API (`Engine::new`, `commit_into`,
  `relayout_with_metrics_into`, `set_viewport`, `set_text_scale`,
  `set_refresh_rate`, `set_text_measurer`, `invalidate_text_measurements`),
  the free function `set_surface_size`, `font_family::{families, Family}`
  (also used by the GTK and AppKit backends), `MEASURE_TEXT_CONTROL`,
  `SCROLLBAR_GUTTER_THIN` and the tab bar constants. The C ABI is therefore
  free to change; the measurer structs differ from pam-native's (section 6).
- Render core ↔ backend: the `Backend` trait (`backend.rs`, 57 methods:
  windows, views, frames, decoration, text and text geometry, inputs, images,
  media, web views, drawings, scroll, text measurement and text-control
  metrics, frames and wakes, clipboard, alerts, appearance, menus, tray, file
  pickers, notifications, window commands, shortcuts, cursor, tooltips,
  window drag, printing, sharing, accessibility, quit) and `BackendEvent`
  going the other way. Each backend exposes `run(application_id, config)`.
- Host CLI: `init`, `dev`, `run`, `build`, `update-key`, `publish-update`,
  `apply-update` (private), `--version`; inside a Windows bundle the host is
  also the launcher under the application's name.
- Environment: `PAM_DESKTOP_*` variables (PHP, HOST, DATA/CACHE/STATE dirs,
  SCRIPT, DUMP_FRAMES, CAPTURE, PROFILE, DEBUG, …), documented in
  `docs/development.md` and `docs/getting-started.md`; all kept.
- On-disk formats that must stay readable: `storage` JSON file, window memory,
  image cache layout, `pam-files/` sandbox, `pam-databases/`, secure storage
  files (`<data>/secure/`, AES-256-GCM, key in the keychain under the SHA-256 of
  the name), bundle `manifest.json`, update stages, feed watermark
  (`.<bundle>.update-feed-seen`), update transaction files.

## 5. Third-party crates and their replacements

The Linux host pulls 280 crates, the whole workspace 416 across targets.

| Crate | Used for | Replacement |
|---|---|---|
| `serde_json` | Manifest, storage file, window memory, frame dump, inspector, error overlay, module payloads (SQLite rows, SFTP listings) | Host: a vendored C JSON reader (cJSON or yyjson, MIT) and a small writer that reproduces serde_json's compact output (struct field order, `BTreeMap` key order for maps, `1.0` for whole floats, Ryu shortest round trip via the C Ryu reference code, Apache-2.0). Tooling: PHP `json_*`. |
| `base64`, `sha2` | Cache names, integrity manifests, digests, downloads | 60-line base64 and a public-domain SHA-256 in C; PHP `base64_*`/`hash()` in tooling. |
| `getrandom` | Ids, keys, nonces | `getrandom(2)`, `arc4random_buf`, `BCryptGenRandom`; PHP `random_bytes`. |
| `aes-gcm` | Secure storage values over the keychain limit | AES-256-GCM from BearSSL (`aes_ct64` + GCM, MIT, constant time), vendored subset. Same file layout, so existing files stay readable. |
| `ed25519-dalek` | Verify signed update feeds and the PAM runtime manifest; generate keys and sign feeds | Host: Monocypher's Ed25519 (`crypto_ed25519_check`, CC0/BSD-2). Tooling (`update-key`, `publish-update`): PHP `sodium_crypto_sign_*`, falling back to `paragonie/sodium_compat` (PAM's reviewed runtime module list in pam `scripts/package-runtime.sh` has no `sodium`). |
| `flate2`, `tar` | Unpacking the PAM runtime and updates on Linux | zlib (system on Linux/macOS) or vendored miniz, plus a ≈ 300-line ustar/pax reader with the same path safety rules. macOS keeps `/usr/bin/ditto`, Windows the System32 PowerShell, as today. |
| `rusqlite` (`bundled`) | `sqlite` module | The SQLite amalgamation vendored at the version `libsqlite3-sys 0.36` bundles today, compiled into the host on every OS (no behaviour drift from system SQLite 3.37 on Ubuntu 22.04). |
| `ureq` (rustls + platform verifier on Linux, native-tls on macOS/Windows) | The `HttpClient` contract (`http` module, downloads, image fetches, updater, runtime install) | Linux and macOS: libcurl (`libcurl.so.4` via `dlopen` on Linux, also copied into a bundle's `lib/`; the system `/usr/lib/libcurl.4.dylib` on macOS). Windows: WinHTTP (system, SChannel), so no TLS library ships. One C `pam_http_client` interface, as the Rust trait is one interface today. |
| `tungstenite` (rustls) | `websocket` module | Own RFC 6455 framer (≈ 600 lines, the same bounds), transport from libcurl `CURLOPT_CONNECT_ONLY` + `curl_easy_send/recv` (Linux, macOS) and the WinHTTP WebSocket API (Windows). |
| `russh`, `russh-sftp`, `tokio` | `ssh` module (sessions, exec, SFTP, port forwarding, shells) | libssh2 (BSD-3) with the mbedTLS backend (Apache-2.0) vendored for every OS, one thread per session with `poll` instead of tokio. Optional feature, as today. |
| `keyring` | Secure storage keychain | Linux: libsecret through `dlopen` (Secret Service; missing library = "no keychain", as today); macOS: Security.framework `SecItem*`; Windows: `CredWriteW`/`CredReadW`. |
| `alacritty_terminal` | VT parser, grid, scrollback, selection of `Terminal` | libvterm (MIT, C99, neovim's) vendored, plus our own scrollback ring and selection (libvterm reports scrolled-off lines through callbacks). The highest behaviour risk among the libraries: proven with recorded byte streams (section 8). |
| `gtk4` (gtk-rs) | GTK 4 | The GTK 4 C API directly; `PamView` with `G_DEFINE_TYPE`. Same 4.6 baseline and `dlsym` lookups (`compat.rs`). Pango, pangocairo, pangoft2 and fontconfig are already called through C declarations. |
| `ksni`, `async-channel` | Tray over D-Bus, cross-thread channels | StatusNotifierItem + DBusMenu exported with GDBus (GIO, already linked), ≈ 500 lines; `g_main_context_invoke`. |
| `x11rb` | Global hotkeys (`XGrabKey`), X11 window ids | libxcb through `dlopen` (X11 only, as today). |
| `libc` | `dlopen`, `malloc_trim`, misc | libc. |
| `objc2`, `block2`, `objc2-*` | AppKit, Foundation, Core Graphics/Text/Image/Foundation, QuartzCore, ImageIO, AVFoundation, AVKit, WebKit, UserNotifications, UniformTypeIdentifiers, Metal | Objective-C (`.m`, ARC) against the SDK. |
| `windows`, `windows-core`, `windows-numerics`, `windows-collections`, `windows-future`, `windows-sys` | Win32, COM (D3D11, DXGI, Direct2D 1.1, DirectWrite, WIC, Media Foundation, UI Automation, OLE, Shell, XPS), WinRT (toasts, share, Storage, XML DOM), IP helper and power probes | C against the Windows SDK with COM through `lpVtbl`. MIDL-generated headers (WIC, MF, UIA, OLE, WebView2, WinRT ABI) have C declarations. DirectWrite and Direct2D 1.1+ headers in the Windows SDK are C++ only: use the widl-generated C headers of mingw-w64 (`d2d1_1.h`, `d2d1_3.h`, `dwrite_3.h`, public domain) or hand-declared vtables of the methods used, guarded by `static_assert`s on slot offsets. Fallback if that proves fragile: one small C++ file that exposes a C API for D2D/DWrite. |
| `webview2-com` | WebView2 | `WebView2.h` (MIDL, C interfaces) and `WebView2LoaderStatic.lib` from the WebView2 SDK. |
| `embed-manifest` (build) | Windows application manifest | A `.rc` + `.manifest` compiled with `rc`/`llvm-rc`. |
| `ttf-parser` (engine) | `asset://` font metrics | Already replaced in pam-native's C engine (`ttf.c`), shared (section 6). |

## 6. Sharing the engine with pam-native

pam-desktop 2.0 started on 2026-11-04 from the PAM Native core ("Start the
2.0 native rewrite from the PAM Native core"). The two engines and wire crates
are forks of each other, so a second port is unnecessary: the desktop engine
becomes a compile-time profile of pam-native's C engine
(`pam-native-norust/engine/`, golden-proven against the Rust native engine,
1734/1734 scripts plus 4500 random seeds; branch `norust/engine`, not yet
merged into pam-native `main`).

### What is identical (after renaming `pam_native_*` to `pam_desktop_*`)
- `grid_template.rs`, `performance.rs`, `scheduler.rs`, `transaction.rs`,
  `ui_language.rs`, `virtualization.rs`: byte identical.
- `auto_safe_area.rs`, `bridge_v2.rs`, `fiber.rs`, `reactive.rs`: only the
  crate name differs.
- `ffi.rs`: the same 21 entry points, statuses, buffer leases and pool, under
  the `pam_desktop_` prefix.
- The wire format: framing, magic numbers, value tags, limits, validation,
  core table 1..=543, extension keys 1001..=1011.
- The layout skeleton: flexbox, grid template, scroll, surfaces, safe area,
  text measurement and cache, TTF metrics, stats.

### What differs
Desktop additions (all in the Chromium-exact layout work of 2026-11-09,
`f2695ba`, plus the window work):
- `layout.rs` code: +1,064 / −127 lines in 88 hunks over pam-native's 4,850:
  every frame snapped to the 1/64 px LayoutUnit grid (`layout_units`), Blink
  centring of free space, Blink line heights, CSS flex shrinking and centring,
  intrinsic sizes of form controls (`InputSize`, `MenuListOptions`),
  `min-width: auto` (`MinWidthAuto`), `LengthUnits` (`ch`), `GridTracks`,
  scrollbar gutters (`ScrollbarGutter/Width/Thickness`), `ScrollBothAxes`,
  `CompositedLayer` (whole-pixel origins).
- New modules: `inline.rs` (803 code lines, inline formatting contexts,
  `TextSpanBoxes`, `TextInlineBlock`, `InlineLevel`, `VerticalAlign`),
  `table.rs` (601, CSS tables: `TableDisplay`, `TableLayout`,
  `BorderCollapse`), `grid_tracks.rs` (87), `font_family.rs` (71).
- `lib.rs`: incremental relayout over a dirty set (full layout only when the
  root changes or nothing is laid out yet).
- `text_measure.rs`: the request carries `span_boxes`/`span_boxes_length` and
  `flags` (was `reserved`; bit 0 `MEASURE_TEXT_CONTROL`), the result carries
  `avg_char_width`/`max_char_width` (Blink `AvgCharWidth`/`MaxCharWidth`);
  `measure_string` and `text_control_metrics` helpers. The C structs are not
  layout-compatible with pam-native's.
- `surface.rs`: `set_surface_size` (thread-local per-surface window sizes for
  modals shown in their own window).
- Wire: desktop table 2001..=2052 and desktop events, `NodeKind::Terminal`,
  `Layout::layout_units`, allocation capped at 4096 entries for untrusted
  counts, error texts say "Pam Desktop" instead of "Pam Native".

pam-native changes the desktop fork never received (seven engine commits
after the fork: 1.49.3/1.49.4 scroll rows and children measured in their own
width, the TV focus keys, 1.50 interaction keys, MediaPlayer tracks, #290–#292
list start anchoring, Icon font inheritance and fitted ScrollView height):
- Wire: extension keys 1012..=1041 (`OnKeyDown`, `CaptureKeys`, focus, clocks,
  progress, reveal, navigation warm-up, media tracks). Desktop defines its own
  `OnKeyDown` (2007) and `CaptureKeys` (2017) in the desktop table; the two
  tables never collide, but each project rejects the other's keys today.
- Layout: React Native/Yoga semantics (ScrollView `flexShrink: 1` and
  content-sized vertical scroll height, percentage main sizes on wrapped
  lines, children of vertical stacks measured inside their own width).

### Plan for one engine
- One source tree: pam-native's `engine/`. Desktop code is compiled only with
  `-DPAM_ENGINE_DESKTOP=1`: new files `src/desktop_inline.c`,
  `src/desktop_table.c`, `src/desktop_grid_tracks.c`,
  `src/desktop_font_family.c`, and `#if PAM_ENGINE_DESKTOP` branches in
  `protocol.c` (key table, node kind 32, error texts, LayoutUnit snapping),
  `layout*.c`, `text_measure.c`, `engine.c` (dirty-set relayout) and
  `surface.c`. Native-only behaviour that desktop does not have is gated
  `#if !PAM_ENGINE_DESKTOP`. The native build compiles none of the desktop
  code, so pam-native's binaries and goldens cannot change.
- The gates are semantic, not a debt: native follows React Native/Yoga,
  desktop follows Blink. A later convergence step may adopt a native fix on
  desktop where Chromium agrees (checked with `scripts/parity/`), one gate at
  a time, as a deliberate behaviour change.
- Headers: `native/pam_native_engine.h` stays as is. A new
  `pam_desktop_engine.h` declares the desktop measurer request/result, its
  setter, `pam_desktop_engine_set_surface_size`, the font family iterator and
  the constants the core uses. Keys stay generated
  (`engine/tools/gen_prop_keys.py`) into one `pam_native_keys.h` with a
  desktop section, and a test checks them against `Protocol.php` of both
  projects.
- Portability work the desktop build needs and native does not: a lock shim
  instead of `<pthread.h>` (SRWLOCK on Windows), `timespec_get` for timings,
  `_Thread_local` under MSVC C11/clang-cl, and the float flags on every
  compiler (`-ffp-contract=off -fno-fast-math`; clang-cl on Windows rather
  than `cl` so that codegen rules are the same as on Linux/macOS).
- Distribution: pam-desktop vendors `engine/` (a copy, not a submodule, since
  the repository root is the Composer package) with `engine/UPSTREAM`
  (pam-native commit + tree hash) written by `scripts/sync-engine.sh`; CI
  fails when the copy differs from the recorded hash. Changes are made in
  pam-native first.

Size: a second port would be ≈ 14k lines of C (the native C engine is 14.3k
for a smaller Rust engine). The shared profile is ≈ 4–4.5k lines of C on top
of pam-native's engine, and the layout engine is maintained once.

## 7. Tests that exist

- Wire: 14 unit tests (enum ranges incl. the desktop table, golden hex frames,
  round trips, limits, UTF-8, non-finite floats, cycles).
- Engine: 204 unit tests (140 in `layout.rs`: `tests`, `css_flex_tests`,
  `auto_safe_area_tests`), the `benchmark` example with budgets (full tree
  1 ms, patch 0.5 ms, full tree p99 2 ms), `layout_dump`,
  `diagnose_frame(s)`; fixture `tests/fixtures/fonts/Inter.ttf`.
- Render core: 249 tests, among them `tests/controllers.rs` (1.2k lines) on
  `RecordingBackend` + `Harness`, `tests/terminal.rs`, `tests/canvas.rs`.
- Backends: GTK 25 (run under xvfb in CI, also on GTK 4.6), AppKit 12,
  Win32 9.
- Host: 145 tests (manifest, bundle, packager, updater with the
  `pam-v2.2.9-linux-x86_64.update.json` feed fixture, runtime install, Windows
  PHP, secure storage, SQLite, WebSocket, SSH `tests.rs` 626 lines).
- PHP: `packages/desktop/tests/run.php` and the tests of the other packages.
- End to end: `scripts/e2e.sh` runs `examples/{slack,spotify,trello,vscode}/tests/e2e.json`
  through the `PAM_DESKTOP_SCRIPT` driver on all three systems in CI.
- Visual: `scripts/visual.sh` (scenario table, Xvfb, baseline per machine,
  per-scenario tolerance), `scripts/shot.sh`, `scripts/parity/` (frames from
  `PAM_DESKTOP_DUMP_FRAMES` against Chromium's `getBoundingClientRect()`),
  `PAM_DESKTOP_CAPTURE` (macOS only, in process).
- Release: glibc 2.35 check, reproducible archive check.

## 8. Approach and parity proofs

Languages: portable C11 for the engine, wire, pixels, render core, host and
Win32 backend; C11 + GLib/GTK for the GTK backend; Objective-C with ARC for
AppKit; PHP 8.5 for tooling. Build: CMake (pkg-config for GTK 4 on Linux,
frameworks on macOS, clang-cl on Windows), engine also keeps its Makefile.
Memory: arenas per frame as in the native engine, bounded pools and caches as
in Rust (every bound kept), no thread or timer running while nothing is
visible (as today). Every stage runs its tests under ASan + UBSan + LSan on
Linux.

Rust stays the reference until each stage is proven; nothing is deleted
before its parity run is green. Every recorder below is built while Rust is
still here and its outputs are stored as SHA-256 per script (plus full output
for a small curated set), so the fixtures stay verifiable after Rust is gone.

### Engine and wire (stage 1)
- Driver: pam-native's `engine/tests/golden/driver.c`, with the symbol prefix
  as a macro and desktop commands (desktop measurer with span boxes and
  control metrics, surface sizes). Recorded against the Rust desktop engine
  built as a staticlib (`cargo rustc -p pam-desktop-engine --features ffi
  --release --crate-type staticlib`), verified against the C engine built
  with `PAM_ENGINE_DESKTOP=1`. Compared at the exported ABI: statuses, output
  buffers (hex), last errors, stats.
- Corpus: (a) every tree the desktop engine's 204 tests lay out, captured by a
  temporary recorder in a scratch copy of the crate; (b) real frames: every
  example and the four e2e clones run with `PAM_DESKTOP_PHP` pointing at a
  recording proxy (a small PHP program that starts the real PHP worker and
  logs both pipes), which captures tree frames, patch frames and the
  viewport/measure sequence without touching the host; (c) pam-native's
  random generator extended with the desktop table and node kind 32 (tables,
  inline boxes, LengthUnits, GridTracks, MinWidthAuto, CompositedLayer,
  scrollbar gutters), invalid frames included.
- Wire byte fixtures from the Rust crate (encode, decode, validation errors),
  as `engine/tools/protocol_fixture_generator.rs` did for native.
- pam-native's own goldens must stay 1734/1734 with the native profile.
- Benchmark budgets of `examples/benchmark.rs` re-run on the C engine.

### Render core (stage 5)
- A canonical trace format (`.pdt`): one line per `Backend` call with every
  argument (floats as exact bit patterns), one line per message written to
  the worker. A Rust trace driver (temporary) feeds a script into the Rust core
  with `RecordingBackend`: worker messages (captured by the proxy), backend
  events (pointer, keys, resizes, frame ticks with fixed timestamps, text
  measurement answers from a deterministic fake), module results. The C driver
  does the same with a C recording backend. Traces must be identical.
- Corpus: the proxy captures above, the e2e scripts of the four clones and
  every scenario of `visual.sh`, plus the inputs of the 249 core tests.
- Module calls answered on worker threads (files, http, image, storage,
  timers) are compared as request/response fixtures, separately from the
  trace, with loopback servers (`modules/test_support.rs` has a loopback
  HTTP/1.1 server).
- Terminal: recorded byte streams (an SSH shell session, `vttest`, colour and
  resize scripts) fed to both emulators; the grid, scrollback, cursor,
  selection and the drawing commands must match.

### Backends (stages 6, 8, 9)
- Replay: a recorded `.pdt` trace played into a backend in a window of fixed
  size and scale, then captured. The Rust backend gets the same replay mode
  (temporary) so that the comparison is pixel-identical on the same machine,
  fonts and toolkit version, with `visual.sh`-style tolerances only for
  scenarios that never settle (video, spinners, clocks).
- Capture: Linux under Xvfb (`shot.sh`/`visual.sh`); macOS
  `PAM_DESKTOP_CAPTURE` (exists); Windows needs an in-process capture first
  (render the D2D target into a WIC bitmap), added to the Rust Win32 backend
  before the port so that baselines can be recorded.
- Events: synthetic input (xdotool on Xvfb, `CGEventPost` on macOS,
  `SendInput` on Windows) against both backends; the `BackendEvent` streams
  must match.
- The backends' own tests (25, 12, 9) are ported; e2e on all three systems.

### Host and tooling (stages 4, 7)
- Tooling commands run with the Rust and the PHP implementation on scratch
  copies of examples (plus broken fixture projects for error paths); external
  tools (`dpkg-deb`, `rpmbuild`, `appimagetool`, `tar`, `ldd`, `hdiutil`,
  `pkgbuild`, `codesign`, `ditto`, `xcrun`, `wix`, `makeappx.exe`,
  `signtool.exe`, `powershell.exe`, `php`) replaced by recording stubs on
  `PATH`; exit codes, stdout, stderr, recorded command lines and the whole
  output tree (paths, bytes, modes) must match. Real tool runs for the
  installers on each system as a second check.
- Host runtime: the 145 host tests ported; module fixtures (SQLite statements
  and rows, WebSocket loopback sessions, secure-storage round trips with old
  files written by the Rust host, update feeds incl. the existing fixture,
  runtime install against a local signed manifest); SSH against an OpenSSH
  server in a container.

## 9. What needs macOS or Windows

Linux (this notebook): engine, wire, pixels and core goldens, GTK backend,
host runtime and Linux packaging, all under Xvfb and sanitizers.

macOS (David's macOS VM): AppKit backend replays and captures; Core Text text
measurement goldens; Keychain secure storage; `ditto`/`codesign`/`hdiutil`/
`pkgbuild`/`xcrun` packaging and update apply; libcurl/TLS trust on macOS;
running the engine and core goldens on Apple clang (float parity);
`aarch64-apple-darwin` builds. `x86_64-apple-darwin` on CI (`macos-15-intel`)
unless the VM can run it.

Windows (no machine listed: CI runners `windows-2025` and `windows-11-arm`, or
a Windows VM to be set up): the whole Win32 backend (D2D, DWrite, WebView2,
Media Foundation, UIA, OLE drag and drop, XPS printing, toasts), the capture
hook, Credential Manager, WinHTTP, the launcher-as-host and PE icon writing,
`windows_php` install, console attach, msi/msix/portable packaging with
`wix`/`makeappx`/`signtool`, engine and core goldens under clang-cl (float
parity) on x64 and arm64.

## 10. Port order, size and risk

Sizes are new first-party lines (C/Objective-C/PHP); Rust → C has been
≈ 1.15–1.3× in pam-native. Vendored libraries (SQLite, libvterm, libssh2 +
mbedTLS, Monocypher, BearSSL subset, cJSON/yyjson, Ryu, miniz) are not counted.

| Stage | Scope | Size | Risk | Proof |
|---|---|---|---|---|
| 0 | Plan (this file) | small | low | |
| 1 | Shared engine + wire: desktop profile in pam-native's C engine; `pam-desktop-engine` becomes a thin Rust wrapper (built with `cc`) over the vendored C engine with the same Rust API, so the Rust host ships on the C engine | ≈ 4.5k C + 1k harness + 0.6k Rust wrapper | high (88 layout hunks, inline, tables) | Desktop goldens byte-identical (captured + proxy + random); native goldens unchanged; 249 core tests, `visual.sh`, `e2e.sh` green; benchmark budgets met |
| 2 | `pam-desktop-pixels` → C, linked into the Rust core the same way | ≈ 0.6k | low | Random and exhaustive buffers byte-identical to Rust |
| 3 | Trace harness: `.pdt` format, Rust trace driver and replay mode, the PHP channel proxy, `pam_desktop_backend.h` (the C vtable of the 57 methods and the event union) | ≈ 2k (temporary Rust + C header) | medium | Rust vs Rust is an empty diff; replay of a trace reproduces the live capture |
| 4 | Tooling → PHP: `init`, `build` (all formats), `update-key`, `publish-update`, launcher icons and PE reading; `bin/pam-desktop` runs these in PHP and execs the host only for `dev`/`run`; pam's `init` no longer needs GTK | ≈ 6k PHP | medium–high | Recording stubs: identical trees, logs, command lines; real installers built on Linux, the Mac VM and a Windows runner |
| 5 | Render core → C in sub-stages: 5a scene/style/props/geometry/color/wiremap; 5b worker channel, runtime loop, driver, frame dump; 5c presenters; 5d interaction, gestures, scrolling, motion, animator; 5e inputs, input format, selection, text, text layout; 5f images, media, web views, drawing, canvas, backdrop; 5g terminal on libvterm; 5h core modules, error overlay, inspector, i18n, toast, marquee, accessibility. Ships inside the Rust host through a temporary adapter that lets the Rust backends implement the C vtable | ≈ 45k C + 1.5k temporary Rust adapter | very high | Identical `.pdt` traces on the corpus; module request/response fixtures; terminal streams; core tests ported; `visual.sh` and e2e on the three systems |
| 6 | GTK backend → C | ≈ 14k | high | Replayed traces pixel-identical under Xvfb against the Rust GTK backend (GTK 4.6 and current); event streams; GTK tests; e2e |
| 7 | Host runtime → C: `main`, PHP discovery and install, worker process, paths, manifest and bundle verification, HTTP client, `secure-storage`, `sqlite`, `websocket`, `updates`, `apply-update`, dev URL handlers. From here the Linux release is built without Rust | ≈ 10k | high | Host tests ported; module fixtures; secure-storage files written by Rust read back; update apply on staged bundles; glibc 2.35 check; reproducible archive |
| 7b | `ssh` module on libssh2 + mbedTLS | ≈ 3k | high | Ported `tests.rs` against a containerised OpenSSH; shell streams into the terminal compared with Rust |
| 8 | AppKit → Objective-C | ≈ 12k | high | Mac VM: replay + `PAM_DESKTOP_CAPTURE` pixel-identical, event streams, e2e |
| 9 | Win32 → C | ≈ 24k | very high | Windows runner/VM: replay + capture pixel-identical, event streams, e2e, x64 and arm64 |
| 10 | Remove `crates/`, `Cargo.*`, `rust-toolchain.toml`, `rustfmt.toml`, the Rust CI steps and the temporary adapters; CMake jobs in `ci.yml`/`release.yml`, same archive names; docs (`architecture.md`, `development.md`, `repository-layout.md`) | small | medium | `release.yml` dry run builds the six archives; the launcher downloads and runs them; e2e on all three systems |

Total: ≈ 113k lines of first-party C/Objective-C (4.5k engine profile, 0.6k
pixels, 45k core, 14k GTK, 12k AppKit, 24k Win32, 13k host runtime incl. SSH),
≈ 6k lines of PHP tooling and ≈ 5k lines of harness, about eight times the
pam-native engine port. The engine share saves ≈ 10k lines of C and a second
layout engine to maintain.

Milestones that ship on their own: after 1 and 2 the released host has no
Rust engine; after 4 the tooling is PHP; after 5 the core is C on all three
systems; after 7 the Linux host has no Rust; after 9 nothing has.

## 11. First stage, ready to start

Stage 1, in this order:

1. Base: pam-native `norust/engine` at `75106cb4` (the C engine, not yet in
   pam-native `main`). Do the desktop profile on a pam-native branch on top of
   it (`norust/engine-desktop`), so pam-native's own goldens run on every
   change; land it in pam-native before pam-desktop vendors it.
2. Recorder: build the Rust desktop engine as a staticlib with the `ffi`
   feature; make `driver.c` prefix-agnostic and add the desktop commands;
   check that the Rust desktop engine replays its own scripts identically.
3. Corpus: capture the trees of the 204 desktop engine tests (scratch copy of
   the crate); write the PHP channel proxy and capture every example and the
   four e2e scripts through `PAM_DESKTOP_PHP`; extend `gen_random.py` (run with
   `python3`) with the desktop table; record all outputs and the wire
   fixtures.
4. Keys and wire: generate the desktop section of `pam_native_keys.h` from
   `pam-desktop-wire`; add the desktop gates to `protocol.c`; wire fixtures
   green.
5. Port, smallest first: text measure request/result and `measure_string`,
   surface sizes, LayoutUnit snapping, dirty-set relayout, `grid_tracks`,
   `font_family`, `table`, `inline`, then the 88 layout hunks. Verify after
   each step with `golden.py verify`.
6. Portability: lock shim, `timespec_get`, build and run the goldens with
   Apple clang on the Mac VM and clang-cl on a Windows runner; ASan/UBSan on
   Linux.
7. Swap: `pam-desktop-engine` becomes the wrapper over the vendored C engine
   (`engine/` + `engine/UPSTREAM` + `scripts/sync-engine.sh`); `cargo test`,
   `visual.sh` and `e2e.sh` green; delete the Rust engine sources.

## 12. Status

- Stage 0: this plan.
- Stages 1–10: not started.
