#!/usr/bin/env bash
# Records live runs of the examples with the GTK host (PAM_DESKTOP_TRACE,
# docs/trace-format.md) into <out>/<name>.pdt, captured 4 s after the start
# (the four clones from scripts/e2e-setup.sh's copies). Each run under its
# own Xvfb and D-Bus. No PAM_DESKTOP_SCRIPT: a script's steps are not
# inputs of the trace, so a driver could not replay them.
#
#   scripts/bench/record-corpus.sh <host> <out>
set -euo pipefail
host=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
mkdir -p "$2"
out=$(cd "$2" && pwd)
root=$(cd "$(dirname "$0")/../.." && pwd)
apps=${PAM_E2E_DIR:-${RUNNER_TEMP:-/tmp}/pam-e2e}
failed=0
record() { # name app-dir
    local name=$1 dir=$2 state
    state=$(mktemp -d)
    local -a env=(PAM_DESKTOP_TRACE="$out/$name.pdt" PAM_DESKTOP_WINDOW=1280x800
        PAM_DESKTOP_STATE_DIR="$state" PAM_DESKTOP_DATA_DIR="$state/data" PAM_DESKTOP_CACHE_DIR="$state/cache"
        GDK_DEBUG=no-portals GTK_USE_PORTAL=0
        PAM_DESKTOP_TRACE_CAPTURE="$out/$name.png" PAM_DESKTOP_TRACE_CAPTURE_AFTER=4000)
    if env -u WAYLAND_DISPLAY "${env[@]}" timeout 120 dbus-run-session -- \
        xvfb-run -a -s "-screen 0 1600x1200x24 -nolisten tcp" "$host" run "$dir" >"$out/$name.log" 2>&1 &&
        [ -s "$out/$name.pdt" ]; then
        echo "recorded $name: $(wc -l <"$out/$name.pdt") lines"
    else
        echo "FAILED $name"; tail -20 "$out/$name.log"; failed=1
    fi
    rm -rf "$state"
}
for app in slack spotify trello vscode; do
    record "$app" "$apps/$app"
done
for example in counter controls lists text canvas motion navigation toast chat images errors links gestures dragdrop; do
    record "$example" "$root/examples/$example"
done
exit $failed
