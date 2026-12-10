# shellcheck shell=bash
# A private virtual display for the Linux end-to-end scripts. Source it, then:
#
#   start_virtual_display <width>x<height>x<depth> || exit 1
#
# starts Xvfb on a free display, exports DISPLAY and sets VIRTUAL_DISPLAY_PID
# (kill it on exit). Xvfb writes the display number to -displayfd once it
# accepts connections; the first start on a fresh machine compiles the keymap
# and reads the fonts first, which can take seconds. The wait ends after
# PAM_XVFB_TIMEOUT seconds (default 30), or as soon as Xvfb exits. Without a
# display number the function fails with Xvfb's output and leaves DISPLAY
# alone: an empty DISPLAY=: only fails later, in the application, with
# "Failed to open display".
start_virtual_display() {
    local screen=$1 timeout=${PAM_XVFB_TIMEOUT:-30}
    local number log display='' started status
    number=$(mktemp)
    log=$(mktemp)
    Xvfb -displayfd 3 -screen 0 "$screen" -nolisten tcp 3>"$number" >"$log" 2>&1 &
    VIRTUAL_DISPLAY_PID=$!
    started=$(date +%s)
    while :; do
        display=$(head -n 1 "$number")
        [[ $display =~ ^[0-9]+$ ]] && break
        display=
        if ! kill -0 "$VIRTUAL_DISPLAY_PID" 2>/dev/null; then
            status=0
            wait "$VIRTUAL_DISPLAY_PID" || status=$?
            echo "virtual display: Xvfb exited (status $status) before reporting a display" >&2
            break
        fi
        if [ $(( $(date +%s) - started )) -ge "$timeout" ]; then
            echo "virtual display: Xvfb did not report a display in $timeout s" >&2
            kill "$VIRTUAL_DISPLAY_PID" 2>/dev/null || true
            wait "$VIRTUAL_DISPLAY_PID" 2>/dev/null || true
            break
        fi
        sleep 0.1
    done
    if [ -n "$display" ] && command -v xdotool >/dev/null 2>&1 \
        && ! DISPLAY=:$display xdotool getdisplaygeometry >/dev/null 2>&1; then
        echo "virtual display: Xvfb reported :$display, but the display does not answer" >&2
        kill "$VIRTUAL_DISPLAY_PID" 2>/dev/null || true
        wait "$VIRTUAL_DISPLAY_PID" 2>/dev/null || true
        display=
    fi
    if [ -z "$display" ]; then
        sed 's/^/    Xvfb: /' "$log" >&2
        VIRTUAL_DISPLAY_PID=
    fi
    rm -f "$number" "$log"
    [ -n "$display" ] || return 1
    export DISPLAY=:$display
    echo "virtual display: :$display after $(( $(date +%s) - started )) s"
}
