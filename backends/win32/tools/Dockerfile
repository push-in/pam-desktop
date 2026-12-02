# Cross toolchain and Wine for the C Win32 backend (stage 9 of
# docs/rustless-plan.md). Builds with mingw-w64 (x86_64-w64-mingw32-gcc),
# runs the tests and trace replays under Wine on a virtual X display.
#   docker build -t pam-win32-wine:local backends/win32/tools
FROM alpine:3.22
RUN apk add --no-cache mingw-w64-gcc make wine xvfb-run mesa-dri-gallium font-dejavu \
    && rm -rf /var/cache/apk/*
ENV WINEDEBUG=-all WINEPREFIX=/wine
