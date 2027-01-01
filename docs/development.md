# Development

This page covers the tools you use while building an application or working on the host: building the host, the error overlay, screenshots on a virtual display, the test suites, static analysis, continuous integration and the debugging switches.

Hot reload and state preservation are described in [Getting started](getting-started.md#hot-reload).

## Building the host

The host is C11: the render core (`core/`), the shared C layout engine vendored from pam-native (`engine/`), the backdrop and shadow compositing (`pixels/`), the runtime and its modules (`host/`, with the SSH module in `host/modules/ssh`) and one backend per system (`backends/gtk`, `backends/appkit`, `backends/win32`) behind the vtable in `include/pam_desktop_backend.h`. No Rust toolchain is needed. The top-level `Makefile` drives everything:

| Command | Result |
| --- | --- |
| `make` | `build/pam-desktop`, the release host: `-O3`, LTO, stripped. GTK 4 backend on Linux, AppKit on macOS. |
| `make DEBUG=1` | `build-debug/pam-desktop`: `-O1 -g`, no LTO, symbols kept. |
| `make windows` | `build/pam-desktop.exe`, cross-built with mingw-w64 with the same flags. |
| `make test` | Unit tests of the core, the host, the SSH module and the pixels. |
| `make asan` | The same under ASan, UBSan and LSan. |
| `make corpus CORPUS=dir` | The C trace driver over a trace corpus; see [Trace format](trace-format.md). |
| `make package VERSION=x.y.z TARGET=<triple>` | The release archive (`scripts/package-host.sh`), in `build/dist`. |
| `make check-engine` | Fails when `engine/` no longer matches `engine/UPSTREAM`. |

`JOBS` sets the parallelism of every sub-make (4 by default). `PKG_CONFIG_PATH` may point at a sysroot with the GTK 4 development packages.

What each system needs to build:

- **Linux** (Ubuntu names): `build-essential pkg-config python3 zlib1g-dev libgtk-4-dev libgstreamer1.0-dev libgstreamer-plugins-base1.0-dev`. WebKitGTK 6 (`libwebkitgtk-6.0-4`) is not needed to build: the host loads it at run time, the first time a `WebView` is shown.
- **macOS**: the Xcode command line tools (Apple clang). The host targets macOS 12 or later.
- **Windows**: mingw-w64 GCC for x64, or llvm-mingw for arm64. From Linux, `make windows` uses `x86_64-w64-mingw32-gcc`; for arm64 add `WINDOWS_PREFIX=aarch64-w64-mingw32- WINDOWS_COMPILER=clang`. On Windows itself, build from an MSYS2 MINGW64 (or CLANGARM64) shell with `make windows WINDOWS_PREFIX=` (and `WINDOWS_COMPILER=clang` on arm64).

`build/pam-desktop --version` prints the version, which lives in `host/src/host.h` (`PAM_DESKTOP_VERSION`). Point the Composer launcher at a local build with `PAM_DESKTOP_HOST=build/pam-desktop`.

## The error overlay

An uncaught error in PHP never leaves a blank window. The worker reports it to the host with its phase, the source around the failing line and the call stack, and the host draws the report itself, above the application. Because the overlay is host chrome, it works even when PHP never produced a first frame.

Every report is also written to the standard error of the host, prefixed with `[pam-desktop]`.

`examples/errors` raises one error of each kind.

### Fatal and non-fatal errors

| Phase | Raised from | Fatal |
| --- | --- | --- |
| Boot | `App::run()` and what runs before the first render | Yes |
| Render | A `render()` method, a theme or the encoder | Yes |
| Event | An element, back, lifecycle or dimension event handler | No |
| Module callback | The callback of a module call that has no failure handler | No |
| Unhandled promise rejection | A rejected promise nobody handled | No |
| Worker | A PHP fatal error that ends the worker: memory or time limit | Yes |

A fatal error means the screen is stale or was never drawn. A non-fatal error means one handler failed and the interface on screen is still the last good frame.

### In development (`pam-desktop dev`)

A **non-fatal** error shows a toast at the bottom of the window. The application stays usable. Pressing the toast opens the full report.

A **fatal** error shows the full report over the window:

- a title for what failed: **Boot error**, **Render error**, **Template error** (a template that does not compile), **Syntax error** (PHP that does not parse), **PHP worker stopped**, and so on;
- the type of the error and its message;
- where it was raised, with the source around the failing line, in the `.pam.php` file you wrote (never in the compiled cache);
- the call stack, with the frames of the framework folded away until you expand them;
- **Dismiss**, **Copy** (the report as plain text, on the clipboard) and **Reload** (restarts the PHP worker).

When several distinct errors are pending, the report steps through them. An error that repeats is counted instead of queued again; at most 50 distinct errors are kept. A dismissed error stays silent until the next reload. Escape dismisses everything while the full report is open.

An error raised inside a template, by a method an expression calls or by a component, is reported as that error, where it was raised: its type, its message and its line, with the template line as the next frame of the stack. An error of the template itself (an expression that does not parse, an unknown component) points at the template line and column.

When the PHP worker ends (a fatal error, `exit()`, a crash), the window keeps its last frame and the report says so: a fatal error shows its message and line; otherwise **PHP worker stopped** says what to do. Saving a file or pressing **Reload** starts a new worker.

Fixing the source is enough: the file watcher reloads the application and the overlay clears, in about a quarter of a second.

### In production (`pam-desktop run`)

Nothing technical is shown to the user.

- A non-fatal error is logged and otherwise ignored.
- A fatal error makes the host reload the application by itself: after 250 ms, then 500 ms, then 1 s.
- If the application still fails after three reloads, the host shows a plain screen that says something went wrong, with a button to try again.
- A frame that reaches the screen counts as a recovery and resets the attempts.

### Handling errors yourself

`App::onError()` registers a listener that runs for every uncaught error, for example to log it:

```php
use Pam\Desktop\App;
use Pam\Desktop\Diagnostics\RuntimeError;

App::onError(function (Throwable $error, RuntimeError $report): void {
    error_log(sprintf('[%s] %s at %s:%d', $report->phase->value, $report->message, $report->file, $report->line));
});
```

Most module APIs take a failure closure, which keeps an expected failure (no network, a missing file) out of the overlay; see [Modules](modules.md#failures).

## The inspector

In `pam-desktop dev`, F12 (or Ctrl+Shift+I) turns the inspector on. The element under the pointer is outlined, and a card next to it shows what the host knows about it: its kind, size and position in the window, every property it has after state styles and transitions (colours as `#AARRGGBB`), the states that have styles (`hover`, `focus`, `group-hover`…), the events it listens to and the kinds of its ancestors.

- A click pins the element, so the pointer can move away, and prints the full description on stderr. Another click releases it.
- F12 or Escape turns the inspector off.
- While it is on, the pointer never reaches the application. Native controls (text fields, web views) keep their own pointer.
- `pam-desktop run` has no inspector.

## Screenshots on a virtual display

`scripts/shot.sh` runs an application on a private X display and captures its window, so nothing appears on your real screen. It is how the examples are checked.

```bash
make

scripts/shot.sh examples/counter /tmp/counter.png
scripts/shot.sh examples/controls /tmp/controls.png 520x600 4
```

```text
scripts/shot.sh <app dir> <output.png> [WIDTHxHEIGHT] [seconds] [-- xdotool arguments… [then more…]]
```

| Argument | Default | Meaning |
| --- | --- | --- |
| `<app dir>` | required | The application to run. |
| `<output.png>` | required | Where the capture is written. |
| `WIDTHxHEIGHT` | `960x640` | Size of the window and of the capture. |
| `seconds` | `4` | How long to wait before interacting and capturing. |
| `-- …` | none | `xdotool` commands to run before the capture. |

To interact before the capture, pass `xdotool` commands after `--`. Separate several commands with a literal `then`:

```bash
scripts/shot.sh examples/counter /tmp/clicked.png 960x640 4 -- mousemove 80 150 click 1
scripts/shot.sh examples/controls /tmp/typed.png 520x600 4 -- mousemove 200 290 click 1 then type 11987654321
```

What the script does:

- starts `Xvfb` on display `:99` if it is not running (set `PAM_SHOT_DISPLAY` for another display);
- disables the desktop portals (`GDK_DEBUG=no-portals`, `GTK_USE_PORTAL=0`) so that file dialogs stay on the virtual display; dark mode then comes from the GTK settings, not from the portal;
- gives the application fresh data, cache and state directories, so every capture starts clean;
- runs `build/pam-desktop run <app dir>` (`PAM_DESKTOP_HOST` names another host; set `PAM_SHOT_MODE=dev` for development mode) with `PAM_DESKTOP_WINDOW` set to the requested size;
- captures the window with ImageMagick's `import`, stops the host and prints the first lines of its log.

It needs `Xvfb`, `xdpyinfo`, `xdotool` and ImageMagick.

### Visual regression

`scripts/visual.sh` captures every example with `shot.sh`, some of them after a click or a scroll, and compares the captures with a baseline:

```bash
make
scripts/visual.sh record            # on a commit you trust
# change the code, build again
scripts/visual.sh check             # all scenarios, about two minutes
scripts/visual.sh check lists chat  # only these
scripts/visual.sh list
```

`check` prints one line per scenario with the number of pixels that differ and exits with an error when any scenario has more than it allows. The capture is kept in `target/visual/current` and an image with the differences highlighted in `target/visual/diff`.

The baseline lives in `target/visual/baseline` and is not committed: fonts, the GTK version and the renderer change pixels, so a baseline is only valid on the machine that recorded it. On one machine the captures are reproducible: two runs of the same build differ in no pixel. The exceptions have a tolerance: the scenarios that never stop moving (`motion`, `media`, the spinner of `controls`, the seconds counter of `modules`, the sliding line of `text`) and `images`, whose status line names the picture the network delivered last. The scenarios, their sizes and tolerances are the table at the top of the script.

## End-to-end scripts

`PAM_DESKTOP_SCRIPT=steps.json pam-desktop run <app>` runs a script against the real window and quits with its result: exit 0 when every step passed, 1 at the first that failed. Actions go through the same core as the user's (pointer, keys, text in fields, shortcuts), so a script runs the same on Linux, macOS and Windows.

```json
[
    {"wait": "Acme Inc"},
    {"click": "engineering"},
    {"expect": "It fails on the second run only"},
    {"type": "Shipped the fix", "into": "#composer"},
    {"submit": "#composer"},
    {"expect": "Shipped the fix"},
    {"key": "CmdOrCtrl+B"},
    {"expectNot": "EXPLORER"}
]
```

| Step | Does |
| --- | --- |
| `{"wait": selector}` | Waits until it is on screen. |
| `{"click": selector}`, `{"doubleClick": …}`, `{"hover": …}` | The pointer at the center of the element. |
| `{"type": "text", "into": selector}` | The text a user types into a field. Without `into`, into the focused one. |
| `{"submit": selector}` | Enter in a field (its `on:submit`). |
| `{"key": "CmdOrCtrl+P"}` | A registered shortcut, else the key for the focused element (`Escape`, `ArrowDown`, `Ctrl+Z`…). |
| `{"expect": selector}`, `{"expectNot": selector}` | Fails unless it shows up, or goes away, within the timeout. |
| `{"sleep": ms}` | Waits. |

A selector is `#testId`, `@accessibility label`, or text the element shows (the smallest element that contains it wins). Each step waits up to `timeout` milliseconds (10000 by default). When one fails, the output lists the texts on screen, top to bottom.

The four clones and `examples/webview` each have one in `examples/<name>/tests/e2e.json`. `scripts/e2e-setup.sh` copies the clones out of the repository and installs them against the working tree (a Composer `path` repository); an example without a `composer.json` of its own, such as `examples/webview`, loads the repository's `vendor/` and runs in place. `scripts/e2e.sh` runs them (on a private virtual display on Linux):

```bash
scripts/e2e-setup.sh                         # PAM_E2E_COMPOSER="pam composer" with an older system PHP
PAM_DESKTOP_HOST=build/pam-desktop scripts/e2e.sh
e2e slack: passed (1s)
e2e spotify: passed (1s)
…
```

CI runs them on Linux, macOS and Windows.

## Tests

### C

```bash
make test        # core, host, ssh module and pixels
make asan        # the same under ASan, UBSan and LSan
make -C backends/gtk test       # GTK backend (own dbus-run-session and xvfb-run)
make -C backends/appkit test    # AppKit backend, on macOS
make -C backends/win32 test     # Win32 backend (Wine, or MSYS2 on Windows)
```

- `core/` tests the render core (layout through the shared engine, the tree diff, text, the terminal) against a backend that records every command. They need no display and no PHP.
- `pixels/` tests the CPU compositing of backdrop blur, translucent fills and box shadows.
- `host/` tests the host runtime and modules and the command line: SQLite, secure storage, the HTTP client against a loopback server, the application paths, the manifest, `init`, packaging and updates.
- `host/modules/ssh/` tests the SSH module; its end-to-end test against OpenSSH is described in [its README](../host/modules/ssh/README.md).

`JOBS` sets the parallel build jobs of every sub-make (4 by default): `make JOBS=2 test`.

Comparing with the old Rust host and re-running the parity harnesses is described in [Parity](parity.md).

### PHP

```bash
php packages/desktop/tests/run.php
```

The PHP suite runs the component core without a host: rendering, the encoder, navigation, lists, gestures, the desktop shell classes and the module APIs against test transports. `composer test --working-dir=packages/desktop` runs the same script.

### Static analysis

```bash
composer install --working-dir=packages/desktop
composer analyse --working-dir=packages/desktop
```

`composer analyse` runs PHPStan with `packages/desktop/phpstan.neon`: level 9 over the paths that file lists. That is a subset of the package, not all of `src`: the classes written for the desktop (`Window`, `Menu`, `Tray`, `Dialog`, `Shortcut`, `Notification`, `Updates`, `UI\Window`, `UI\WebView`, toasts) and the parts of the shared core that are held to that level.

### Template diagnostics

When a component loads, its template is checked against what the renderer uses. An attribute that a built-in tag (`View`, `Column`, `Row`, `Grid`, `Text`, `Span`, `Pressable`, the `Touchable*` tags, `Icon`, `Image`, `Input`, `TextInput`, `Scroll`, `ScrollView`, `VirtualizedList`, `GestureDetector`, `Switch`, `Link`, `Modal`, `DragSource`, `DropTarget`) does not know is an error with the file, line and the attribute meant, instead of being ignored. The same goes for an `on:` event the tag never emits, and for an attribute of a `.pam` component tag that is neither one of its props, nor an attribute of its root element, nor an event:

```text
PAM2401 unknown attribute Text.color, did you mean textColor? at src/Screens/Card.pam.php:12:5.
```

```text
PAM2401 unknown event Pressable.on:pres, did you mean on:press?
PAM2401 unknown prop SplitView.sizee, did you mean size?
```

Common slips are named directly (`color` → `textColor`, `maxLines` → `numberOfLines`, `src` → `source`, `onClick` → `on:press`); other names get the closest known attribute. In `pam-desktop dev` the error overlay shows it at boot, and the PHP tests of an app fail on it. `p-*`, `@*`, `data-*`, `aria-*` and `variant:*` are not checked here; components with a contract check their own props.

A bound attribute that evaluates to `null` leaves its property unset (`:textColor="$active ? '#FFF' : null"` falls back to the stylesheet), for every property.

`vendor/bin/pam-desktop check` reports all of these without starting the host or opening a window, and does not stop at the first one. It runs the entry file of the application (the `entry` of `pam-desktop.json`, `index.php` by default) up to `App::run()`, so every `App::components()` root it declares is checked (DesktopUI's too), compiles each component into a private temporary cache (the application's `.pam-desktop` cache is left alone) and prints one line per diagnostic, then a summary:

```text
$ vendor/bin/pam-desktop check
src/Screens/Badge.pam.php:21:1 PAM2403 Expected a native numeric CSS value in src/Screens/Badge.pam.php, got banana
src/Screens/Profile.pam.php:17:9 PAM2401 unknown attribute Text.color, did you mean textColor?
src/Screens/Profile.pam.php:18:9 PAM2401 action save does not exist on App\Screens\Profile
pam-desktop check: 3 diagnostics (12 components in 2 roots).
```

| Code | Diagnostic |
| --- | --- |
| `PAM2401` | Template contract: unknown action, prop, event or built-in attribute, missing required prop. A language 1 template may call any method, so there only a missing one is reported; language 2 also needs `#[Action]`. |
| `PAM2402` | Template or component compile error. |
| `PAM2403` | Invalid CSS in a `<style>` block, `app.css` or an imported stylesheet (the first one of each component). |
| `PAM2404` | Route error from `routes.php`: unknown route, missing or mistyped parameter in a literal `navigate()`, `redirect()` or `<Link>`. |
| `PAM2405` | Template expression that cannot run: a syntax error (`{{ $count + }}`), or a bare call to a method the component does not have or that is not public (`p-if="missing()"`). Calls on values (`$row->label()`) are only known at runtime. |
| `PAM2400` | The entry file failed before `App::run()`. |

It exits 0 when there is nothing to report and 1 otherwise, so a CI step can run it before the slower suites. `--json` prints `{"ok", "components", "roots", "diagnostics": [{"file", "line", "column", "code", "message"}]}` instead; `--src=<dir>` (repeatable) checks those directories instead of the entry's roots, and `--entry=<file>` names another entry file.

### Testing your own components

The package ships helpers in `Pam\Desktop\Testing`. `mount()` runs a component through its real lifecycle without a host:

```php
use function Pam\Desktop\Testing\mount;

$counter = mount(new Counter());
$counter->render();

assert(str_contains($counter->text(), 'Count: 0'));

$counter->unmount();
```

`text()` returns the text of the rendered tree; `render()` renders again and returns the root element.

## Continuous integration

Two workflows live in `.github/workflows/`. **Neither has run yet**: what follows is what they are written to do.

### `ci.yml`

Runs on pushes to `main`, on pull requests, by hand, and as a job of the release workflow.

The Linux job (Ubuntu 24.04, PHP 8.5, the C toolchain, `libgtk-4-dev`, the GStreamer development packages, `libwebkitgtk-6.0-4`, `gstreamer1.0-plugins-good`, `xvfb`, `xdotool`) runs these checks, which you can run locally in the same order:

```bash
make check-engine
xvfb-run -a make test
xvfb-run -a make asan
dbus-run-session -- xvfb-run -a make -C backends/gtk -j4 test
make

composer validate --strict composer.json
composer validate --strict packages/desktop/composer.json
composer install --working-dir=packages/desktop --no-interaction --prefer-dist
composer test --working-dir=packages/desktop
composer analyse --working-dir=packages/desktop

sh -n scripts/package-host.sh scripts/test-host-cache.sh scripts/check-glibc.sh
php -l packages/desktop/bin/pam-desktop
scripts/test-host-cache.sh
```

It then runs `composer install` at the root, builds the host, starts `examples/counter` under `xvfb-run` and waits for a window named "PAM Desktop counter", and packs the host twice with `scripts/package-host.sh` to check that both archives are identical.

The Linux baseline job runs on Ubuntu 22.04 (glibc 2.35, GTK 4.6, the oldest supported system): the GTK backend tests, a host build, and `scripts/check-glibc.sh build/pam-desktop 2.35`, which fails when the host needs a newer glibc. The backend is built against GTK 4.6; a GTK function newer than that is declared in `backends/gtk/src/compat.c`, looked up at run time, and needs a GTK 4.6 fallback.

The Windows cross job builds `pam-desktop.exe` with mingw-w64 on Ubuntu (`make windows`) and runs the Win32 backend, host and core tests under Wine.

A last job runs on a macOS runner and on a Windows runner (MSYS2 MINGW64): the AppKit or Win32 backend tests, a host build (`make`, or `make windows WINDOWS_PREFIX=`), the PHP suite and the end-to-end scripts of the four clones.

### `release.yml`

Runs when a tag `v*` is pushed:

1. Fails unless the tag is the version in `host/src/host.h` (`PAM_DESKTOP_VERSION`) and the `HOST_VERSION` of `packages/desktop/bin/pam-desktop`.
2. Builds the host with `make` (release flags) for `x86_64-unknown-linux-gnu`, `aarch64-unknown-linux-gnu`, `aarch64-apple-darwin` and `x86_64-apple-darwin`, and with `make windows` in MSYS2 for `x86_64-pc-windows-msvc` (mingw-w64 GCC) and `aarch64-pc-windows-msvc` (llvm-mingw); the Windows archives keep the `msvc` names the launcher downloads. The Linux hosts are built on Ubuntu 22.04 (glibc 2.35, GTK 4.6), the oldest supported system, and the build fails if a host needs a newer glibc.
3. Packs each one with `scripts/package-host.sh`, uploads it, and reports the ID of its artifact and the SHA-256 of its archive as outputs of the job.
4. Runs the checks of `ci.yml` beside the builds.
5. Once every build passed, the `attest` job downloads the artifacts by the reported IDs, refuses a reported digest that is not for the exact release file name, checks the archives with `sha256sum --check --strict` against the digests the build legs reported (not against the `.sha256` that came in the same artifact) and attests only those archives, with a `.sha256` for each that it writes from the same digest line.
6. Once the checks and the attestations passed, the publish job downloads the same artifacts one directory each and runs `scripts/release-assets.sh`. It fails unless there are exactly the six hosts of this version, each with its `.sha256`, and unless `gh attestation verify` finds for every archive a provenance attestation that `release.yml` made for this run's commit in this very run, naming that file with its digest. A file any other job of the run uploaded, or a genuine host of another run renamed, is refused. The `.sha256` files are computed again from the verified archives.
7. Publishes `pam-desktop-<version>-<target>.tar.gz` and its `.sha256` from that verified directory on the GitHub release of the tag. These are the files `vendor/bin/pam-desktop` downloads. A manual run with `publish` unchecked stops before this step.

The workflow token is read-only. Only the `attest` job gets OIDC and the attestations permission, and it checks nothing out and runs no code of the repository, of apt, MSYS2 or a toolchain: a compromised build tool cannot attest a file of its choosing, and no other job can make an attestation the publish job accepts. Only the publish job may write the release and read attestations. No checkout keeps the token. Every action is pinned by commit, and Dependabot (`.github/dependabot.yml`) keeps the pins current.

### Packing a host by hand

```bash
make package VERSION=x.y.z TARGET=x86_64-unknown-linux-gnu
# or, for any binary:
scripts/package-host.sh <host binary> <output directory> <version> <target>
```

`make package` builds `build/pam-desktop` and writes the archive to `build/dist`.

The script writes `pam-desktop-<version>-<target>.tar.gz` and its `.sha256` in the output directory. The archive holds `pam-desktop-<version>-<target>/bin/pam-desktop` (`pam-desktop.exe` for a Windows target) next to `LICENSE` and `NOTICE`, with fixed owners, modes and dates (`SOURCE_DATE_EPOCH`, zero by default), so the same binary always gives the same archive. A binary that runs on the build machine must report the version it is packed as.

`scripts/test-release-assets.sh` runs `scripts/release-assets.sh` against a stand-in `gh` (a swapped, extra, missing or symlinked host, a host attested by another run, a wrong checksum) and checks the contract of `release.yml`: only `attest` has OIDC and checks nothing out, the build legs report their artifact IDs and digests, `attest` and publish download by those IDs, and publish downloads, verifies and attaches in that order.

`scripts/test-host-cache.sh` checks how the launcher prunes its cache: it keeps the host of the installed version and the two most recent other versions, and removes download directories left behind for more than a day.

## Debugging switches

| Switch | Effect |
| --- | --- |
| `PAM_DESKTOP_PROFILE=1` | Times each interaction on standard error: the PHP handler and render of every event and flush, the host's layout of each committed frame, the native view work it caused and the frame painted after it (`[pam-desktop profile] @<ms> ...`, the wall clock modulo 100 s lines worker and host up). GTK lists the heaviest backend calls (`create_view 1.3×120`: milliseconds × calls). |
| `PAM_DESKTOP_DEBUG=1` | Logs every pointer press, every key press (with its modifiers and the focused node) and every event sent to PHP on the host's standard error. |
| `PAM_DESKTOP_WINDOW=800x600` | Forces the size of the first window. |
| `PAM_DESKTOP_STATE_DIR`, `PAM_DESKTOP_DATA_DIR`, `PAM_DESKTOP_CACHE_DIR` | Absolute paths that isolate a run from the application's real files. |
| `PAM_DESKTOP_PHP=/path/to/php` | Runs the worker with another PHP executable. |
| `PAM_DESKTOP_CAPTURE=/path/shot.png` | macOS: writes the content of the first visible window to a PNG `PAM_DESKTOP_CAPTURE_AFTER` seconds (3 by default) after it shows. It renders the layer tree in the process, so it needs no screen recording permission and works on a locked session, but leaves out layer shadows, masks and Core Image filters. |
| `PAM_DESKTOP_WORKER=/path/to/pam-desktop-worker` | Runs another copy of the worker bootstrap. |
| `PAM_DESKTOP_STRICT=1` | Makes `BuildConfiguration::strict()` true in development. |
| `PAM_DESKTOP_FRAME_GC=0` | Leaves PHP's cycle collector on its own schedule. |
| `PAM_DESKTOP_TEXT_GAMMA` | GTK: `0` draws text with GSK glyphs instead of the default Chromium glyph atlas. macOS: `1` draws glyphs as Chromium's Skia masks (opt-in). See [Text rendering](text-rendering.md). |
| `PAM_DESKTOP_FULL_PRESENT=1` | Windows backend: presents every frame whole instead of the changed regions. |
| `PAM_DESKTOP_BACKDROP_BLUR=0` | Windows backend: paints views with `backdropBlur` without the blur. |
| `GTK_USE_PORTAL=0` | Linux: dark mode is read from the GTK settings instead of the desktop portal. |
| `PAM_DESKTOP_HOST=/path/to/pam-desktop` | `vendor/bin/pam-desktop` runs that host instead of the downloaded one. |
| `PAM_DESKTOP_DUMP_FRAMES=/path/frames.json` | Writes every node's frame to a JSON file after each layout change; see [Layout parity with a web build](#layout-parity-with-a-web-build). `{window}` in the path becomes the window id. Off by default, at no cost. |

Other things that help:

- **Standard error is the log.** PHP warnings, `echo` and `var_dump` output, `error_log()` and the host's own `[pam-desktop]` messages all appear where you started `pam-desktop`.
- **A rejected frame is reported, not fatal.** `[pam-desktop] frame rejected: …` followed by a complete re-render points at an encoding problem.
- **Development state lives in the project.** Delete `.pam-desktop/` to start from nothing: stored values, databases, caches, the navigation stack and the appearance preference.
- `pam-desktop --version` prints the version of the host.

## Layout parity with a web build

When a desktop screen reimplements a web or Electron page, a screenshot diff says that pixels differ but not which box moved. Two tools compare the boxes themselves.

1. **Native frames.** Start the application with `PAM_DESKTOP_DUMP_FRAMES=/tmp/frames.json`. After each layout change the host rewrites the file (atomically) with one entry per node:

   ```json
   {"window": 1, "scale": 1.0, "nodes": [
     {"id": 7, "parent": 3, "kind": "Text", "testId": "", "label": "", "text": "Clientes",
      "layout": [245.0, 298.421875, 821.046875, 24.0], "content": [245.0, 298.421875, 821.046875, 24.0],
      "painted": [245.0, 298.0, 821.0, 24.0]}
   ]}
   ```

   `layout` is the frame in window coordinates on the 1/64 px grid Chromium uses (LayoutUnit), `content` the box inside a text's padding and border, and `painted` the frame snapped to device pixels as it is drawn. Scrolled content is in window coordinates at its current offset. Without the variable nothing is written and nothing is computed.

2. **Chromium boxes.** `scripts/parity/electron-dom.cjs` loads a page in Electron and writes the `getBoundingClientRect()` box of every element that holds text (its border box and its content box) with `scripts/parity/dom-rects.js`, which also works in Playwright or Puppeteer:

   ```sh
   xvfb-run -a npx electron scripts/parity/electron-dom.cjs "http://127.0.0.1:5173/#/orders" /tmp/dom.json --size 1200x800 --wait 3000
   ```

   Requests outside the page's origin are blocked and the pointer is parked in a corner, so hover styles stay off. Serve the web build with the same data the desktop build uses (a fixture answered by the HTTP layer works well).

3. **Compare.** `scripts/parity/compare_frames.py /tmp/frames.json /tmp/dom.json` matches texts in reading order (case-insensitively, so `text-transform` does not matter) and prints, for each pair, how far every edge is from Chromium's and marks with `*` the edges that land on another device pixel, which is what a screenshot comparison sees. It exits with 1 while any edge is marked, so it can gate a check.

   ```text
   'Ana Silva'      native y= 401.9219 h= 15.0000  chromium y= 402.4219 h= 15.0000  top=-0.500 bottom=-0.500
   'RISCO BAIXO'    native y= 657.4219 h= 16.0000  chromium y= 657.9219 h= 16.0000  top*=-0.500 bottom*=-0.500
   ```

   Useful options: `--x-min 216` ignores a shared sidebar, `--edges top,bottom` checks only vertical edges (a native text often spans its column while the web element is shrink-wrapped, so its left and right edges differ without any pixel moving), `--dom-box border` compares border boxes instead of content boxes, `--all` lists equal pairs too.

   A difference that starts at one text and continues below it points at the box right above: in the example the rows of a `<table>` start half a pixel lower in Chromium because a collapsed border is shared half and half between rows.

## Related

- [Getting started](getting-started.md) for `dev`, `run` and the environment.
- [Architecture](architecture.md) for how errors and frames travel between the two processes.
- [Platforms](platforms.md) for cross-checking the macOS and Windows backends.
