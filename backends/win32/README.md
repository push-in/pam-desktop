# Win32 backend in C (stage 9)

C port of `crates/pam-desktop-win32`. It implements the vtable of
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
- The ABI is the COM ABI, the same one the Rust crate uses.
- The header is regenerated mechanically:

```
W=~/.cargo/registry/src/*/windows-0.62.2/src/Windows/Win32/Graphics/Direct2D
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

The Rust twin is the temporary `crates/pam-desktop-win32/src/trace.rs`,
run through `examples/trace_replay.rs`. It does exactly the same, so the
two runs compare byte for byte. Cross-build it offline:

```
PATH=<dir with x86_64-w64-mingw32-* wrappers that docker exec into the container>:$PATH \
CARGO_TARGET_X86_64_PC_WINDOWS_GNU_LINKER=x86_64-w64-mingw32-gcc \
CARGO_TARGET_X86_64_PC_WINDOWS_GNU_RUSTFLAGS="-L native=<copy of windows_x86_64_gnu-0.52.6/lib>" \
cargo build --offline -p pam-desktop-win32 --example trace_replay --target x86_64-pc-windows-gnu
```

Copy `WebView2Loader.dll` (from the `webview2-com-sys` build dir) next to
the Rust executable. Then compare the two runs:

```
cmp c.png rust.png
python3 tools/compare_events.py c.events rust.events    # time_ms masked
```

## Pixel parity on a Windows runner or VM (later step)

1. On Windows 10 1809+ or 11 x64, install:
   - Rust stable with the `x86_64-pc-windows-gnu` target;
   - MSYS2, with `pacman -S mingw-w64-ucrt-x86_64-gcc make python`, or
     llvm-mingw.

   Have the WebView2 runtime present, as it is on Windows 11.
2. Build the C side:
   `make -C backends/win32 CC=x86_64-w64-mingw32-gcc AR=x86_64-w64-mingw32-ar`.
3. Build the Rust side:
   `cargo build --release -p pam-desktop-win32 --example trace_replay --target x86_64-pc-windows-gnu`.
   Copy `WebView2Loader.dll` next to it.
4. Run the unit tests: `backends\win32\build\w32_tests.exe`. Every check
   must pass, including `test_draws_svg_upright`, which is skipped under
   Wine.
5. For every `.pdt` under `crates/pam-desktop-ui/tests/traces` (and the
   recorded app traces), run both replays at 100 %, 150 % and 200 % display
   scale. Use the same arguments for both, with `settle-ms` 1000 and the
   matching `replay/scripts/*.input` when there is one:
   ```
   build\trace_replay.exe T.pdt c.png 1000 S.input c.events
   target\...\examples\trace_replay.exe T.pdt rust.png 1000 S.input rust.events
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
   `make CC=aarch64-w64-mingw32-clang AR=llvm-ar`. Build Rust for
   `aarch64-pc-windows-gnullvm`. Repeat steps 4 and 5 on a Windows arm64
   machine.
8. ASan: build with llvm-mingw `CFLAGS="-O1 -g -fsanitize=address"`. Run
   `w32_tests.exe` and the replays on Windows. The ASan runtime for mingw
   is clang only; it is not in the Wine image.

## What Wine does not support (measured in this image, wine-10.7 / alpine 3.22)

See the stage 9 report. In short:

- SVG documents (`ID2D1DeviceContext5::CreateSvgDocument`) fail.
- DirectWrite hit testing is partial.
- The Direct2D effects are stubbed: shadow, Gaussian blur, color matrix
  and composite.
- There is no DirectComposition.

Features that rely on these are compared only on Windows.
