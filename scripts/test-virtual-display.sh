#!/usr/bin/env bash
# Tests scripts/lib/virtual-display.sh with the real Xvfb and with stand-ins
# on PATH: one that starts 8 s late (a first start that compiles the keymap),
# one that exits at once, one that never reports a display and one that
# reports a display it does not serve.
#
#   scripts/test-virtual-display.sh      (Linux, Xvfb and xdotool installed)
set -euo pipefail

root=$(cd "$(dirname "$0")/.." && pwd)
real=$(command -v Xvfb)
work=$(mktemp -d "${TMPDIR:-/tmp}/virtual-display.XXXXXX")
trap 'rm -rf "$work"' EXIT
failures=0
fail() { echo "FAIL $1" >&2; failures=$((failures + 1)); }

# Runs start_virtual_display in a subshell with $1 as Xvfb (or the real one)
# and an empty DISPLAY. Prints: <status> <DISPLAY> <geometry or -> <seconds>,
# then the function's stderr.
probe() {
    local stand_in=$1
    (
        unset DISPLAY
        if [ -n "$stand_in" ]; then
            mkdir -p "$work/$stand_in"
            cp "$work/$stand_in.sh" "$work/$stand_in/Xvfb"
            chmod +x "$work/$stand_in/Xvfb"
            PATH="$work/$stand_in:$PATH"
        fi
        # shellcheck source=scripts/lib/virtual-display.sh
        . "$root/scripts/lib/virtual-display.sh"
        started=$(date +%s)
        status=0
        start_virtual_display 1280x1024x24 >/dev/null 2>"$work/stderr" || status=$?
        geometry=$( [ -n "${DISPLAY:-}" ] && xdotool getdisplaygeometry 2>/dev/null | tr ' ' x || echo -)
        echo "$status ${DISPLAY:--} $geometry $(( $(date +%s) - started ))"
        cat "$work/stderr"
        [ -z "${VIRTUAL_DISPLAY_PID:-}" ] || kill "$VIRTUAL_DISPLAY_PID" 2>/dev/null || true
    )
}

printf '#!/bin/sh\nsleep 8\nexec %s "$@"\n' "$real" >"$work/slow.sh"
printf '#!/bin/sh\necho "Fatal server error: (EE) no screens found" >&2\nexit 1\n' >"$work/dead.sh"
# Reports a display it does not serve.
printf '#!/bin/sh\necho 987 >&3\necho $$ > %s/liar.pid\nexec sleep 600\n' "$work" >"$work/liar.sh"
# Keeps fd 3 open and never writes to it; the pid file proves it was killed.
printf '#!/bin/sh\necho $$ > %s/silent.pid\nexec sleep 600\n' "$work" >"$work/silent.sh"

read -r status display geometry seconds < <(probe '')
if ! { [ "$status" = 0 ] && [[ $display =~ ^:[0-9]+$ ]] && [ "$geometry" = 1280x1024 ]; }; then
    fail "the real Xvfb: status $status, DISPLAY $display, geometry $geometry"
fi

output=$(probe slow)
read -r status display geometry seconds <<<"$output"
if ! { [ "$status" = 0 ] && [[ $display =~ ^:[0-9]+$ ]] && [ "$geometry" = 1280x1024 ] && [ "$seconds" -ge 8 ]; }; then
    fail "an Xvfb that starts 8 s late: $output"
fi

output=$(probe dead)
read -r status display geometry seconds <<<"$output"
if ! { [ "$status" = 1 ] && [ "$display" = - ] && [ "$seconds" -le 2 ] \
    && grep -q 'Xvfb exited (status 1) before reporting a display' <<<"$output" \
    && grep -q 'Xvfb: Fatal server error: (EE) no screens found' <<<"$output"; }; then
    fail "an Xvfb that exits at once: $output"
fi

output=$(PAM_XVFB_TIMEOUT=2 probe silent)
read -r status display geometry seconds <<<"$output"
if ! { [ "$status" = 1 ] && [ "$display" = - ] && [ "$seconds" -ge 2 ] && [ "$seconds" -le 4 ] \
    && grep -q 'Xvfb did not report a display in 2 s' <<<"$output"; }; then
    fail "an Xvfb that never reports a display: $output"
fi
pid=$(cat "$work/silent.pid")
! kill -0 "$pid" 2>/dev/null || { fail "the silent Xvfb ($pid) is still running"; kill "$pid"; }

output=$(probe liar)
read -r status display geometry seconds <<<"$output"
if ! { [ "$status" = 1 ] && [ "$display" = - ] && grep -q 'Xvfb reported :987, but the display does not answer' <<<"$output"; }; then
    fail "an Xvfb that reports a display it does not serve: $output"
fi
pid=$(cat "$work/liar.pid")
! kill -0 "$pid" 2>/dev/null || { fail "the lying Xvfb ($pid) is still running"; kill "$pid"; }

[ "$failures" = 0 ] || exit 1
echo "virtual display: 5 cases passed"
