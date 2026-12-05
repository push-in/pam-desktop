#!/usr/bin/env bash
# Records live runs of the examples with the GTK host (PAM_DESKTOP_TRACE,
# docs/trace-format.md) into <out>/<name>.pdt: the four clones driven by
# their tests/e2e.json (from scripts/e2e-setup.sh's copies), the others
# captured 3 s after the start. Each run under its own Xvfb and D-Bus.
#
#   scripts/bench/record-corpus.sh <host> <out>
set -euo pipefail
host=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
mkdir -p "$2"
out=$(cd "$2" && pwd)
root=$(cd "$(dirname "$0")/../.." && pwd)
apps=${PAM_E2E_DIR:-${RUNNER_TEMP:-/tmp}/pam-e2e}
failed=0
record() { # name app-dir [script]
    local name=$1 dir=$2 script=${3:-} state
    state=$(mktemp -d)
    local -a env=(PAM_DESKTOP_TRACE="$out/$name.pdt" PAM_DESKTOP_WINDOW=1280x800
        PAM_DESKTOP_STATE_DIR="$state" PAM_DESKTOP_DATA_DIR="$state/data" PAM_DESKTOP_CACHE_DIR="$state/cache"
        GDK_DEBUG=no-portals GTK_USE_PORTAL=0)
    if [ -n "$script" ]; then
        env+=(PAM_DESKTOP_SCRIPT="$script")
    else
        env+=(PAM_DESKTOP_TRACE_CAPTURE="$out/$name.png" PAM_DESKTOP_TRACE_CAPTURE_AFTER=3000)
    fi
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
    record "$app" "$apps/$app" "$apps/$app/tests/e2e.json"
done
for example in counter controls lists text canvas motion navigation showcase toast; do
    record "$example" "$root/examples/$example"
done
exit $failed
