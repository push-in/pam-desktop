# Win32 backend in C (stage 9)

C port of the Rust crate `pam-desktop-win32` (now removed). It implements the vtable of
`include/pam_desktop_backend.h`, and every function keeps the name of its
Rust counterpart (`render_window`, `window_proc`, `paint_view`, …).

## Reaching Direct2D from C

The Windows SDK and mingw-w64 ship `d2d1.h`, `d2d1_1.h`, and later headers
as C++ only. In those headers the interfaces are classes, and C sees no
vtables. DirectWrite, D3D11, DXGI and WIC do have C headers (`COBJMACROS`).

`tools/gen_d2d1_vtbl.py` writes `include/d2d1_vtbl.h`: 115 flattened C
vtables (`pd_ID2D1DeviceContext_Vtbl`, …). It builds them from the
metadata of the `windows` 0.62 crate, which keeps the exact method order of
the SDK. A call goes through `D2(Interface, object, Method, args…)`.

- Struct and enum types come from mingw's `d2d1*.h`, because their C parts
  compile.
- Older overloads that a later interface redeclares get a `_v1` suffix.

We chose this over a C++ shim for three reasons:

- There is no C++ runtime and no second compiler.
- The ABI is the COM ABI, the same one the Rust crate used.
- The header is regenerated mechanically (it is checked in; regenerating
  needs a copy of the sources of the `windows` 0.62.2 crate, for their
  metadata, and the mingw-w64 headers):

```
W=<windows-0.62.2 crate sources>/src/Windows/Win32/Graphics/Direct2D
python3 tools/gen_d2d1_vtbl.py $W/mod.rs $W/Common/mod.rs <mingw include>/all.h > include/d2d1_vtbl.h
```

## Build, tests and replay (Docker + Wine, no Windows)

```
docker build -t pam-win32-wine:local backends/win32/tools       # alpine + mingw-w64 + wine + xvfb, 1.31 GB
docker run -d --rm -v $PWD:$PWD -e HOME=/tmp/h -e WINEPREFIX=/tmp/h/wine pam-win32-wine:local sleep infinity
docker exec -w $PWD/backends/win32 $CID make -j4                # lib, build/w32_tests.exe, build/trace_replay.exe
docker exec -e WINEDLLOVERRIDES='mscoree,mshtml=;winedbg.exe=d' $CID xvfb-run -a sh -c 'wineboot -i; wineserver -w'
docker exec -w $PWD/backends/win32 -e WINEDLLOVERRIDES='mscoree,mshtml=;winedbg.exe=d' $CID \
    xvfb-run -a wine build/w32_tests.exe
docker exec -w $PWD/backends/win32 $CID make ubsan              # UBSan, trap mode (build-ubsan/)
```

Let the prefix finish `wineboot -i`. If it is cut short, the WIC PNG
encoder is never registered and `CreateEncoder` fails with `0x80070002`.

The replay tool reads a trace and writes three outputs: a PNG of the
window, captured in process, and an events log.

```
trace_replay.exe <trace.pdt> <capture.png> [settle-ms] [input-script|-] [events.pdt]
```

The steps of a run:

1. It applies the backend calls of the trace (`replay/apply.c`, shared
   with the GTK agent).
2. It waits for the images the trace awaits.
3. It captures the main window into the PNG. The capture is
   `render_capture_window`: Direct2D draws into an offscreen bitmap, which
   is read back as premultiplied BGRA and written as a WIC PNG.
4. It plays the optional input script. The script posts real window
   messages (see `replay/scripts/counter-clicks.input`).
5. It logs every backend event as an `< event …` line.

The Rust twin is a pinned reference binary, the `trace_replay` example of
the removed Rust crate ([Parity](../../docs/parity.md)). It does exactly the
same, so the two runs compare byte for byte. Keep `WebView2Loader.dll` next
to it (the Rust replay links it dynamically). The C side needs no DLL: when
none is next to the executable, `webview.c` finds the runtime the way
Microsoft's static loader does (the EdgeUpdate client key of the WebView2
runtime, then `EmbeddedBrowserWebView.dll`'s
`CreateWebViewEnvironmentWithOptionsInternal`), so `pam-desktop.exe` ships
alone, as the Rust 2.3.1 one did. Under Wine both fail with the same
"File not found." Then compare the two runs:

```
cmp c.png rust.png
python3 tools/compare_events.py c.events rust.events    # time_ms masked
```

## Pixel parity on a Windows runner or VM (later step)

1. On Windows 10 1809+ or 11 x64, install:
   - MSYS2, with `pacman -S mingw-w64-ucrt-x86_64-gcc make python`, or
     llvm-mingw.

   Have the WebView2 runtime present, as it is on Windows 11.
2. Build the C side:
   `make -C backends/win32 CC=x86_64-w64-mingw32-gcc AR=x86_64-w64-mingw32-ar`.
3. Take the Rust side from the pinned reference set
   ([Parity](../../docs/parity.md)), with `WebView2Loader.dll` next to it.
4. Run the unit tests: `backends\win32\build\w32_tests.exe`. Every check
   must pass, including `test_draws_svg_upright`, which is skipped under
   Wine.
5. For every `.pdt` of the reference trace corpus
   ([Parity](../../docs/parity.md)), run both replays at 100 %, 150 % and 200 % display
   scale. Use the same arguments for both, with `settle-ms` 1000 and the
   matching `replay/scripts/*.input` when there is one:
   ```
   build\trace_replay.exe T.pdt c.png 1000 S.input c.events
   <reference>\trace_replay.exe T.pdt rust.png 1000 S.input rust.events
   fc /b c.png rust.png
   python tools\compare_events.py c.events rust.events
   ```
   Run it in an interactive desktop session, not a service session: DXGI
   needs a desktop.
6. Repeat on the WARP adapter, which is deterministic across GPUs.
   Disable the display adapter in Device Manager, or use a VM without a
   GPU. Both backends then fall back to `D3D_DRIVER_TYPE_WARP`
   (`device_new`).
7. arm64: build the C side with llvm-mingw
   `make CC=aarch64-w64-mingw32-clang AR=llvm-ar`. Repeat steps 4 and 5 on
   a Windows arm64 machine (step 5 needs an arm64 Rust replay in the
   reference set).
8. ASan: build with llvm-mingw `CFLAGS="-O1 -g -fsanitize=address"`. Run
   `w32_tests.exe` and the replays on Windows. The ASan runtime for mingw
   is clang only; it is not in the Wine image.

## Results under Wine (2026-12-02, all modules ported)

Every Rust module has its C counterpart (no stubs left):
`input.c`, `shell.c` (menu bar, accelerators, popup menus, alerts, file
dialogs, tray, toasts and badges, hot keys), `media.c` (Media Foundation
engine), `webview.c` (WebView2 through its C COM vtables,
`include/webview2_vtbl.h`), `dragdrop.c`, `menu_theme.c`, `accessibility.c`
(UI Automation fragment providers as C COM objects), `instance.c`,
`share.c` (WinRT `DataTransferManager`), `printing.c`. Accelerator labels
upper-case keys with Rust's own `char::to_uppercase` table
(`src/upper_table.h`, generated by a Rust tool that went with the Rust
sources; all
1,112,064 scalar values checked against Rust, `ß` → `SS`).

| Check | Result |
|---|---|
| `w32_tests.exe` | 92/92 checks passed |
| `w32_tests.exe`, UBSan trap build | 92/92 checks passed |
| Trace replays | 27/27 run without crashes, in the normal and the UBSan builds |
| PNGs, C vs Rust | 27/27 byte-identical (UBSan build too) |
| Event streams, C vs Rust | 27/27 identical |
| `counter-clicks` with its input script | PNG and 21/21 events identical |
| Direct2D objects | all released at exit (`WINEDEBUG=trace+d2d`, factory refcount reaches 0) |

The traces are the 27 that stage 3 recorded on GTK. Under Wine, `media`
and `webview` match because both backends meet the same failure
("Media playback failed (Not implemented.)", "The WebView2 runtime is not
installed"): the success paths are not exercised.

## What only a real Windows can prove

Wine either lacks these APIs or stubs them, so the traces above cannot
tell the C and Rust backends apart there:

- WinRT toasts and taskbar badges (`ToastNotificationManager`,
  `BadgeUpdateManager`), toast activation, and the AppUserModelID they need.
- The share sheet (`DataTransferManager`, `ShowShareUIForWindow`,
  `StorageFile` resolution, the `IIterable<IStorageItem>` handed over).
- UI Automation clients (Narrator, Inspect, Accessibility Insights) walking
  the fragment tree, patterns, property and notification events, and the
  `IAccPropServices` names of native edit controls.
- Media Foundation playback: `IMFMediaEngine` events, video frames, the
  controls overlay over a real video, device-loss recovery.
- WebView2 pages with the Evergreen runtime installed: navigation,
  messages, focus moves, retire and close paths.
- OLE drag and drop with Explorer and other applications, drag images
  (`IDragSourceHelper`).
- Dark menus (uxtheme ordinals 133/135/136, `WM_UAHDRAWMENU*`).
- Visual dialogs: `TaskDialogIndirect`, `IFileDialog`, `PrintDlgW` and
  real GDI spooling to a printer, tray icon and balloon visuals.
- The single-instance handover between two real processes
  (`WM_COPYDATA` to the message-only window, foreground rights).
- DWM attributes, SVG documents, text hit testing, Direct2D effects
  (blur, shadow, color matrix), `Present1` dirty rects (table below).
- Multi-monitor DPI changes, and arm64 / ASan builds (section above).

## What Wine does not support (measured in this image: wine-10.7, alpine 3.22)

We collected these with `WINEDEBUG=fixme+all,err+all` while running the
unit tests and both replays, plus the `test_effects_draw` and
`test_draws_svg_upright` probes.

| Call | What Wine does | What the backend loses under Wine |
|---|---|---|
| `ID2D1DeviceContext5::CreateSvgDocument` | stub, `E_NOTIMPL` | SVG images (`svg_rasterize`) fail with `image-failed` |
| `IDWriteTextLayout::HitTestPoint` / `HitTestTextPosition` | stubs | caret and selection geometry, `text_index_at` / `text_caret_rect` (always index 0) |
| `CreateEffect(CLSID_D2D1GaussianBlur)` | `D2DERR_EFFECT_IS_NOT_REGISTERED` | blur filters and backdrop blur are skipped |
| `CreateEffect(Shadow / ColorMatrix / Composite)` + `DrawImage(effect output)` | created, draw nothing | box shadows, text shadows and color filters are not painted |
| `IDXGISwapChain1::Present1` dirty rects | ignored, full present | none visible: the partial present path is not exercised |
| `DwmSetWindowAttribute` (dark title bar, corners, backdrop) | stub | title bar theming |
| `SetCurrentProcessExplicitAppUserModelID` / `Get…` | stubs | taskbar identity |
| `ID3D10Multithread::SetMultithreadProtected` | stub | nothing seen |
| UI Automation (`UiaReturnRawElementProvider`, `UiaRaise…`) | stubs | screen readers |

Pixels involving these calls, and SVG or shadow traces, are compared only
on Windows. The counter trace uses none of them, so it compares fully.
