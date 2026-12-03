#!/bin/sh
# Builds the Windows part of the host with mingw-w64 and runs its tests
# under Wine. Meant for a throwaway container (Alpine with mingw-w64-gcc,
# make, wine and xvfb-run) with the host/ folder mounted read-only at
# /src; nothing is written there.
#   docker run --rm --network none -v "$PWD:/src:ro" IMAGE sh /src/tests/windows-build.sh
set -eu
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd /src
tar --exclude='./build*' --exclude='./rust-recorder/target' -cf - . | tar -xf - -C "$work"
cd "$work"
make -j4 windows
export WINEDEBUG=-all
[ -n "${WINEPREFIX:-}" ] || export WINEPREFIX="$work/wine"
wineboot -i >/dev/null 2>&1 || true
status=0
for t in json_test windows_test core_adapter_test host_test net_test; do
    echo "== $t.exe (wine)"
    xvfb-run -a wine "build-windows/$t.exe" || status=1
done
exit $status
