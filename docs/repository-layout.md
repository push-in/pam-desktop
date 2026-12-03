# Repository layout

Moved out of the README; nothing was removed.

```text
Makefile               builds the host (make, make test, make windows, make package); see docs/development.md
core/                  platform-neutral render core in C: the scene, controllers, modules, the terminal, trace tools
engine/                the shared C layout engine and wire protocol, vendored from PAM Native (do not edit; engine/UPSTREAM)
pixels/                Skia-exact CPU compositing of backdrop blur, translucent fills and box shadows
include/               pam_desktop_backend.h, the vtable every backend implements
backends/gtk/          Linux backend (GTK 4)
backends/appkit/       macOS backend (AppKit)
backends/win32/        Windows backend (Win32, Direct2D, DirectWrite)
host/                  the pam-desktop executable: command line, HTTP, SQLite, secure storage, packaging and updates
host/modules/ssh/      the SSH module (vendored libssh2, Mbed TLS, Monocypher)
packages/desktop/      the PHP package (Pam\Desktop), the Composer launcher, the worker bootstrap, the init skeleton and tests
packages/desktop-ui/   ready controls (Pam\DesktopUi)
packages/charts/       charts (Pam\Desktop\Charts), drawn with packages/canvas/
packages/desktop-printing/  native printing of text documents and receipts
examples/              one runnable application per feature
scripts/               shot.sh captures an example on a virtual display; visual.sh compares the examples with a baseline; package-host.sh packs a release archive; check-engine.sh checks engine/ against engine/UPSTREAM
.github/workflows/     ci.yml (checks) and release.yml (host archives of a tag)
docs/                  this documentation
```
