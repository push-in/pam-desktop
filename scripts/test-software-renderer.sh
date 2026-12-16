#!/usr/bin/env bash
# Without a GPU the host draws with Cairo and keeps Mesa's software OpenGL
# and Vulkan (llvmpipe and lavapipe, both on libLLVM) out of its process; on
# GTK 4.16 and later, where Vulkan is the default renderer, lavapipe alone
# kept about 75 MB in an idle host. Opens examples/counter, waits for its
# window, then checks the host's mappings, its idle PSS and that GTK did not
# reject the switches the host set.
#
#   scripts/test-software-renderer.sh [host]   default: build/pam-desktop
#
# Linux, with Xvfb and xdotool, after `composer install` in this checkout. A
# machine with a GPU (a render node other than vgem, or /dev/nvidia0) is
# skipped: the host leaves GTK's choice alone there. PAM_PSS_BUDGET_KB sets
# the idle PSS that fails the test (default 61440: the software renderers
# start above 90 MB, Cairo stays near 30 MB).
set -uo pipefail

root=$(cd "$(dirname "$0")/.." && pwd)
host=${1:-$root/build/pam-desktop}
budget=${PAM_PSS_BUDGET_KB:-61440}
title="PAM Desktop counter"

if [ -e /dev/nvidia0 ]; then
    echo "skip: /dev/nvidia0 is a GPU"
    exit 0
fi
for node in /dev/dri/renderD*; do
    [ -e "$node" ] || continue
    driver=$(basename "$(readlink "/sys/class/drm/$(basename "$node")/device/driver" 2>/dev/null)" 2>/dev/null)
    if [ "$driver" != vgem ]; then
        echo "skip: $node is a GPU (${driver:-unknown driver})"
        exit 0
    fi
done

work=$(mktemp -d "${TMPDIR:-/tmp}/software-renderer.XXXXXX")
pid=
cleanup() {
    [ -z "$pid" ] || kill "$pid" 2>/dev/null
    [ -z "${VIRTUAL_DISPLAY_PID:-}" ] || kill "$VIRTUAL_DISPLAY_PID" 2>/dev/null
    rm -rf "$work"
}
trap cleanup EXIT
if [ -z "${DISPLAY:-}" ]; then
    # shellcheck source=scripts/lib/virtual-display.sh
    . "$root/scripts/lib/virtual-display.sh"
    start_virtual_display 1280x800x24 || exit 1
fi

# The renderer settings of a user would be kept; this is the default path.
env -u GSK_RENDERER -u GDK_DEBUG -u GDK_DISABLE -u WAYLAND_DISPLAY GSK_DEBUG=renderer \
    "$host" run "$root/examples/counter" >"$work/host.log" 2>&1 &
pid=$!
for _ in $(seq 1 60); do
    xdotool search --onlyvisible --name "$title" >/dev/null 2>&1 && break
    kill -0 "$pid" 2>/dev/null || break
    sleep 0.5
done
failures=0
fail() { echo "FAIL $1"; failures=$((failures + 1)); }
if ! xdotool search --onlyvisible --name "$title" >/dev/null 2>&1; then
    fail "the window of examples/counter did not open"
    sed 's/^/    /' "$work/host.log"
    exit 1
fi
sleep 3
software=$(grep -oE '(libvulkan_lvp|libLLVM|swrast_dri|libgallium)[^ ]*' "/proc/$pid/maps" | sort -u | tr '\n' ' ')
pss=$(awk '/^Pss:/ { print $2 }' "/proc/$pid/smaps_rollup")
renderer=$(grep -oE 'Using renderer [A-Za-z]+|Gsk[A-Za-z]*Renderer' "$work/host.log" | head -n 1)
echo "GTK $(pkg-config --modversion gtk4 2>/dev/null || echo '?'), renderer: ${renderer:-not reported}, idle PSS: ${pss} kB"

[ -z "$software" ] || fail "the host mapped Mesa's software renderers: $software"
[ "$pss" -le "$budget" ] || fail "idle PSS ${pss} kB is above ${budget} kB"
if grep -q 'Unrecognized value' "$work/host.log"; then
    fail "GTK rejected a switch: $(grep 'Unrecognized value' "$work/host.log" | head -n 1)"
fi
if [ "$failures" -ne 0 ]; then
    sed 's/^/    /' "$work/host.log"
    exit 1
fi
echo "PASS the host draws without Mesa's software renderers"
