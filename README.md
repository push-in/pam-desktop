<div align="center">

<picture>
  <source media="(prefers-color-scheme: dark)" srcset=".github/assets/banner-dark.svg">
  <img src=".github/assets/banner-light.svg" width="880" alt="pam-desktop: Native desktop applications written in PHP. No Electron, no Node.js, no web view.">
</picture>

**Native desktop applications written in PHP.**<br>
Components, state and styles in PHP; a native C host that lays the tree out and drives real platform views.<br>Plain C and PHP: no Rust, no Electron, no Node.js, no web view in the rendering path.

[![Packagist](https://img.shields.io/packagist/v/pushinbr/pam-desktop?label=packagist&color=f53003)](https://packagist.org/packages/pushinbr/pam-desktop)
[![Latest release](https://img.shields.io/github/v/release/push-in/pam-desktop?label=release&color=e3a008)](https://github.com/push-in/pam-desktop/releases/latest)
![PHP 8.5](https://img.shields.io/badge/php-8.5-777bb4)
[![CI](https://img.shields.io/github/actions/workflow/status/push-in/pam-desktop/ci.yml?branch=main&label=ci)](https://github.com/push-in/pam-desktop/actions/workflows/ci.yml)
[![License](https://img.shields.io/github/license/push-in/pam-desktop?color=1f6feb)](LICENSE)

[Documentation](https://pamphp.com/desktop/overview/) · [Install](#install) · [Quick example](#quick-example) · [Platforms](#platform-support) · [Features](#features) · [Docs](#docs) · [Issues](https://github.com/push-in/pam-desktop/issues)

</div>

<a id="install"></a>
## <picture><img src=".github/assets/icons/terminal.svg" width="22" height="22" alt=""></picture> Install

Create a project with the PAM CLI and run it:

```sh
pam init my-app --template desktop
cd my-app && pam desktop dev
```

`pam init --template desktop` (PAM 2.2.12 and later) requires `pushinbr/pam-desktop` `^2.1`, installs it and runs `pam desktop init`, which writes a small application: a router, a home screen as a `.pam.php` template with scoped CSS, design tokens, a service and a test. `pam desktop dev` needs no argument (it finds the nearest `pam-desktop.json`), reloads the window about 0.3 s after a save and keeps `#[State]` values. Without PHP on the machine, the host installs it (the PAM runtime on Linux and macOS, the official windows.php.net build on Windows).

`pam desktop` runs the package's launcher, which downloads the native host of the installed version for the current system from the [GitHub release](https://github.com/push-in/pam-desktop/releases/latest) (Linux, macOS and Windows, x86_64 and aarch64), verifies its SHA-256 and runs it. `PAM_DESKTOP_HOST` points the launcher at a host built from source. To build and run from a checkout, see [Examples](docs/examples.md).

> PAM Desktop 2.0 is a different product from 1.x. Version 1 rendered a web interface in a Servo web view behind a typed command gateway; version 2 renders a native interface from PHP components. Applications written for 1.x do not run on 2.x. See [Migrating from 1.x](docs/migrating-from-1.x.md).

<a id="quick-example"></a>
## <picture><img src=".github/assets/icons/code.svg" width="22" height="22" alt=""></picture> Quick example

`examples/counter/index.php`:

```php
<?php

declare(strict_types=1);

use Pam\Desktop\App;
use Pam\Desktop\Component;
use Pam\Desktop\Attributes\State;
use Pam\Desktop\Style;
use Pam\Desktop\UI\Button;
use Pam\Desktop\UI\Column;
use Pam\Desktop\UI\Text;

require __DIR__.'/../../vendor/autoload.php';

final class Counter extends Component
{
    #[State]
    public int $count = 0;

    public function render(): Column
    {
        return Column::make(
            Text::make('PAM Desktop')->style(new Style(fontSize: 28, fontWeight: 700)),
            Text::make("Count: {$this->count}")->style(new Style(fontSize: 18)),
            Button::make('Increment')->onPress(function (): void {
                $this->count++;
            }),
        )->style(new Style(padding: 24, gap: 16));
    }
}

App::run(new Counter());
```

Assigning to a `#[State]` property schedules a render. The host receives a patch with the one text that changed.

<a id="platform-support"></a>
## <picture><img src=".github/assets/icons/grid.svg" width="22" height="22" alt=""></picture> Platform support

| Platform | Support | Notes |
| --- | --- | --- |
| Linux | GTK 4 (`backends/gtk`) | The reference backend. Every example and every feature was run and checked on Linux. |
| macOS | AppKit (`backends/appkit`) | Run on macOS 26 (x86_64) in a VM without a GPU: core examples, hot reload, input, a real application and a DMG from `pam-desktop build`. Not run on Apple Silicon; blur, media, web views, notifications, printing and drag and drop not verified. |
| Windows | Win32 + Direct2D/DirectWrite (`backends/win32`) | Built and run on Windows Server 2025 in CI (MSYS2 MinGW): the Win32 backend tests, the end-to-end scripts of the examples that have one (`slack`, `spotify`, `trello`, `vscode`, `webview`) and the PHP install the host does on a machine without PHP. Also cross-built with mingw-w64 from Linux, with the tests under Wine. Not yet tried by hand on a Windows 10 or 11 desktop. |

<a id="requirements"></a>
## <picture><img src=".github/assets/icons/shield.svg" width="22" height="22" alt=""></picture> Requirements

| Requirement | Notes |
| --- | --- |
| PHP 8.5 | The `php` executable on `PATH`, or `pam` (the host then runs `pam exec`), or the path in `PAM_DESKTOP_PHP`. On Linux and macOS without any of them, the host installs the PAM runtime, which embeds PHP; on Windows it downloads the official PHP 8.5 build from windows.php.net (checked on Windows in CI, `scripts/e2e-windows-php.sh`). |
| Composer | To install the `pushinbr/pam-desktop` package. |
| Linux, to run a released host | glibc 2.35 or newer, GTK 4.6 or newer and the GStreamer plugins for media (Ubuntu 22.04, Debian 12, Fedora 36 and later). WebKitGTK 6 (`libwebkitgtk-6.0-4`, Ubuntu 24.04 and later) only for applications that show a `WebView`. The released host is built on Ubuntu 22.04 and uses the GTK features newer than 4.6 when the installed GTK has them. |
| A C11 compiler and `make` | Only to build the host from a checkout: `make` builds `build/pam-desktop`. No Rust toolchain. |
| Linux, to build | `build-essential pkg-config python3 zlib1g-dev libgtk-4-dev libgstreamer1.0-dev libgstreamer-plugins-base1.0-dev` (Ubuntu names); GTK 4.6 or newer. |
| macOS, to build | The Xcode command line tools (Apple clang); the host targets macOS 12 or later. |
| Windows, to build | mingw-w64 GCC (x64) or llvm-mingw (arm64): `make windows`, cross from Linux or from an MSYS2 shell. |

The tray and global shortcuts on Linux are always built in and need no extra system library. Build and test commands: [Development](docs/development.md#building-the-host); what each platform feature does: [Platforms](docs/platforms.md).

The host starts the backend of the system it was built for. Two things were not verified on Linux either: the accessibility tree with a real screen reader, and global shortcuts through the Wayland portal (X11 key grabs were verified). Per-feature status: [Platforms](docs/platforms.md); first-run checklist: [First run on macOS and Windows](docs/first-run-macos-windows.md).

<a id="how-it-works"></a>
## <picture><img src=".github/assets/icons/layers.svg" width="22" height="22" alt=""></picture> How it works

A PAM Desktop application is a PHP script. It declares components with reactive state and returns a tree of elements (`Column`, `Row`, `Text`, `Button`, `Input`, `VirtualizedList`…), using the same component syntax as PAM Native, the mobile sibling of this project.

The `pam-desktop` host starts that script in a PHP worker process and talks to it over stdin and stdout in binary frames. For every frame the host lays the tree out, computes the difference from the previous one and updates real platform views:

- GTK 4 on Linux
- AppKit on macOS
- Win32 with Direct2D and DirectWrite on Windows

Rendering never goes through a web view. A `WebView` element exists for the cases where an application wants to embed a page.

The host does not wait for PHP to animate, scroll, track gestures, play media or edit text. PHP runs when an event needs application logic and sleeps otherwise.

<a id="features"></a>
## <picture><img src=".github/assets/icons/widgets.svg" width="22" height="22" alt=""></picture> Features

| Area | What you get | Document |
| --- | --- | --- |
| Components | Layout, text with inline boxes, buttons, inputs (masks, currency, decimal), switches, content-sized lists, scroll views, modals with backdrop blur, bottom sheets, stack navigation with a header, tabs | [Components](docs/components.md) |
| Templates | `.pam.php` single-file components: expressions with enums, constants and value methods, `<Slot :content>`, per-component error isolation | [Templates](docs/templates.md) |
| Styling | `Style` and scoped CSS laid out like Chromium (1/64 px LayoutUnits, Blink line heights): state selectors with `:focus-within` and `:focus-visible`, `@media`, CSS tables, inline formatting (`inline`, `inline-block`, `vertical-align`), `position: sticky`, two-axis scrolling, classic and thin scrollbars with `scrollbar-color`, `ch` units, form controls sized like Blink, font stacks and packaged fonts, line breaking, `white-space`, `backdrop-filter` and box shadows matching Skia, fractional grid tracks, dark mode, text scale | [Styling](docs/styling.md), [Grid tracks](docs/grid-tracks.md) |
| Controls | Select, Autocomplete, MultiSelect, DatePicker, Toast and the window toast service, Checkbox, Slider, Popover, rich Tooltip, SplitView, virtualized TreeView, CodeEditor, ProgressButton (`Pam\DesktopUi`) | [DesktopUI](docs/desktop-ui.md) |
| Internationalization | Framework defaults in English, Portuguese and Spanish, following the system or `I18n::use()`, overridable per app and per component | [Internationalization](docs/i18n.md) |
| Charts | Line, area, bar, donut, sparkline, progress ring on the native canvas (`Pam\Desktop\Charts`) | [Charts](docs/charts.md) |
| Code | Syntax highlighting of 18 languages with VS Code's themes, and a Language Server Protocol client (`Pam\Desktop\Code`) | [Code](docs/code.md) |
| Sign-in | OAuth 2.0 / OpenID Connect with PKCE through the system browser and the app's URL scheme, tokens in the keychain, refreshed for you (`Pam\Desktop\Auth`) | [Sign-in with OAuth](docs/auth.md) |
| Markdown | Markdown as native rich text and boxes: lists, tasks, quotes, code, tables, links, mentions, Slack's mrkdwn (`Pam\Desktop\Markdown`) | [Markdown](docs/markdown.md) |
| Desktop shell | Main window control (remembered size), secondary windows, menu bar, context menus with shortcuts, tray, local and global shortcuts, key capture, file dialogs, notifications with buttons, a count badge, typed drag and drop, clipboard | [Desktop shell](docs/desktop-shell.md) |
| Media and web | Images with a disk cache, video and audio, embedded web pages, vector and freehand canvases | [Media and web](docs/media-and-web.md) |
| Motion | Transitions (also on `:hover` and `:focus`, colours included), presets, animation programs, gesture detectors, drag contracts, swipeable rows, native pan and zoom | [Animation and gestures](docs/animation-and-gestures.md) |
| Modules | Key/value storage, file sandbox and save dialog, HTTP, WebSocket, SQLite with guarded transactions and migrations, secure storage, printing, timers, device information and status, links and deep links with a single instance, toasts, alerts | [Modules](docs/modules.md) |
| Accessibility | Roles, labels, states and actions mapped to AT-SPI, NSAccessibility and UI Automation; announcements; text selection; keyboard navigation | [Accessibility](docs/accessibility.md) |
| Development | Hot reload with state preservation, the error overlay, the visual inspector (F12), `pam-desktop check` (every template/CSS diagnostic without a window), frame dumps compared with Chromium, screenshots on a virtual display, test suites, static analysis, CI | [Development](docs/development.md) |
| Internals | Processes, the frame protocol, the render core, the `Backend` contract, threading | [Architecture](docs/architecture.md) |
| Compatibility | Host and SDK versions, the property table and what an older host refuses | [Compatibility](docs/compatibility.md) |
| Shipping | Packaging and installers | [Distribution](docs/distribution.md) |
| Updates | Application updates | [Updates](docs/updates.md) |

Capabilities that only exist on phones in PAM Native (location, contacts, sensors, biometrics, SMS…) are not part of PAM Desktop. Their class names are still known: using one throws a `PluginException` that names the optional package it belongs to.

<a id="examples"></a>
## <picture><img src=".github/assets/icons/sparkle.svg" width="22" height="22" alt=""></picture> Examples

Four clones of desktop apps, written only with PAM and PAM Desktop (no web view, no JavaScript) and recorded live on Linux:

<table>
  <tr>
    <td width="50%"><a href="examples/slack"><img src="examples/slack/demo.gif" alt="Slack clone: hover actions, threads, reactions, DMs and search"></a><br><b><a href="examples/slack">Slack</a></b>: threads, reactions, hover actions, DMs, search.</td>
    <td width="50%"><a href="examples/spotify"><img src="examples/spotify/demo.gif" alt="Spotify clone: library, shelves, playlists, player and search"></a><br><b><a href="examples/spotify">Spotify</a></b>: library, shelves, playlists, the player with sliders, search.</td>
  </tr>
  <tr>
    <td width="50%"><a href="examples/trello"><img src="examples/trello/demo.gif" alt="Trello clone: dragging cards between lists, card detail and inline add"></a><br><b><a href="examples/trello">Trello</a></b>: drag and drop between lists, rich cards, the card dialog.</td>
    <td width="50%"><a href="examples/vscode"><img src="examples/vscode/demo.gif" alt="VS Code clone: explorer, tabs, syntax colours, Quick Open and shortcuts"></a><br><b><a href="examples/vscode">VS Code</a></b>: the project's own tree, tabs, syntax colours, Quick Open.</td>
  </tr>
</table>

Every directory under [`examples/`](examples) is a runnable application that exercises one feature: `slack`, `spotify`, `trello`, `vscode`, `counter`, `showcase`, `controls`, `lists`, `chat`, `navigation`, `motion`, `gestures`, `images`, `media`, `webview`, `canvas`, `shell`, `windows`, `dragdrop`, `text`, `modules`, `links`, `toast`, `errors`, `web-defaults`, `terminal`. What each one shows and how to run them from a checkout: [docs/examples.md](docs/examples.md). Directory and package map: [docs/repository-layout.md](docs/repository-layout.md).

<a id="docs"></a>
## <picture><img src=".github/assets/icons/book.svg" width="22" height="22" alt=""></picture> Docs

- [Getting started](docs/getting-started.md)
- [Components](docs/components.md)
- [Templates](docs/templates.md)
- [Styling](docs/styling.md)
- [Grid tracks](docs/grid-tracks.md)
- [DesktopUI](docs/desktop-ui.md)
- [Charts](docs/charts.md)
- [Markdown](docs/markdown.md)
- [Code](docs/code.md)
- [Sign-in with OAuth](docs/auth.md)
- [Desktop shell](docs/desktop-shell.md)
- [Media and web](docs/media-and-web.md)
- [Animation and gestures](docs/animation-and-gestures.md)
- [Modules](docs/modules.md)
- [Accessibility](docs/accessibility.md)
- [Development](docs/development.md)
- [Architecture](docs/architecture.md)
- [Compatibility](docs/compatibility.md)
- [Platforms](docs/platforms.md)
- [First run on macOS and Windows](docs/first-run-macos-windows.md)
- [Distribution](docs/distribution.md)
- [Updates](docs/updates.md)
- [Migrating from 1.x](docs/migrating-from-1.x.md)
- [Examples](docs/examples.md)
- [Repository layout](docs/repository-layout.md)
- [Terminal in the C core](docs/terminal.md)
- [Changelog](CHANGELOG.md)

<a id="evaluated-packages"></a>
## Evaluated packages

Third-party C code the host vendors or considered. Downloads are
n/a for C libraries shipped as tarballs (no package registry counts them).

| package | license | latest version | downloads | decision |
| --- | --- | --- | --- | --- |
| [libvterm](https://www.leonerd.org.uk/code/libvterm/) | MIT | 0.3.3 (2023-01-15) | n/a | **Used** in `core/vendor/libvterm` for the terminal (stage 5g): small, plain C99, no dependencies, packaged by every distribution. Only its parser is used, with an opt-in vte-compatible mode and two overflow fixes ([PATCHES.md](core/vendor/libvterm/PATCHES.md)); the grid, scrollback, reflow and selection are a port of alacritty_terminal so the terminal behaves as the Rust version did ([docs/terminal.md](docs/terminal.md)). |
| libvterm as vendored by Neovim | Apache-2.0 (Neovim) and MIT | in-tree, no release | n/a | Not used: a fork inside Neovim's tree, not released on its own. |
| [libtsm](https://github.com/Aetf/libtsm) | MIT, with LGPL-2.1+ parts | 4.x | n/a | Not used: state model further from alacritty's (no reflow), and the LGPL parts complicate static linking. |
| [VTE](https://gitlab.gnome.org/GNOME/vte) | LGPL-3.0+ | GNOME release train | n/a | Not used: a GTK widget, C++ internals, LGPL. |
| [libghostty-vt](https://github.com/ghostty-org/ghostty) | MIT | no stable C API yet | n/a | Not used: Zig toolchain and an API not yet declared stable. |
| [st](https://st.suckless.org/) | MIT | 0.9.x | n/a | Not used: the emulator is part of an X11 program, not a library, and has no scrollback. |

<a id="pam-ecosystem"></a>
## <picture><img src=".github/assets/icons/plug.svg" width="22" height="22" alt=""></picture> Part of the PAM ecosystem

<p align="center"><picture>
  <source media="(prefers-color-scheme: dark)" srcset=".github/assets/pam-wordmark-dark.svg">
  <img src=".github/assets/pam-wordmark-light.svg" height="56" alt="PAM">
</picture></p>

PAM runs PHP natively on servers, desktops and phones. This repository is one piece of it.

| [**PAM**](https://github.com/push-in/pam) | [**PAM Native**](https://github.com/push-in/pam-native) | [**Ecosystem**](https://github.com/push-in/pam#ecosystem) |
| --- | --- | --- |
| the runtime and CLI | native Android and iOS apps in PHP | every official package and plugin |

<sub>Docs: [pamphp.com](https://pamphp.com/introduction/) · [Issues](https://github.com/push-in/pam-desktop/issues)</sub>

<p align="center"><sub><a href="LICENSE">MIT License</a>. The reactive PHP component core, the binary wire protocol and the layout and diff engine started as a copy of <a href="https://github.com/push-in/pam-native">PAM Native</a> and remain under the Apache License 2.0; <a href="NOTICE">NOTICE</a> lists the origin release and the directories that hold the copied code. The two projects do not depend on each other; fixes are ported between them by hand.<br>Made in Brazil by Pushin</sub></p>
