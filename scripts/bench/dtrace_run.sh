#!/bin/sh
# One host run under DTrace (bench diagnostics, macOS; needs sudo):
#
#   scripts/bench/dtrace_run.sh <host> <app dir> <script.json> <out> <seconds>
#
# Samples the pam-desktop process on CPU at 997 Hz with its user stacks
# (scripts/bench/dtrace_top.py reads <out>) from before the launch until
# <seconds> later. The script must keep the host running past that (end it
# with a sleep): DTrace names the frames when it stops, while the process
# is still there.
set -eu
host=$1 app=$2 script=$3 out=$4 seconds=$5
state=$(mktemp -d)
sudo dtrace -q -x ustackframes=100 -x aggsize=16m -o "$out" -n "
profile-997 /execname == \"pam-desktop\"/ { @[ustack(100)] = count(); }
profile-997 /arg1/ { @names[execname] = count(); }
tick-1s /++ticks >= $seconds/ { exit(0); }
END { trunc(@names, 6); printa(\"EXEC %s %@d\\n\", @names); }
" 2> "$state/dtrace.err" &
tracer=$!
# DTrace takes a moment to enable its probes; -q hides the "matched" line,
# so wait for the first tick's worth instead.
sleep 3
PAM_DESKTOP_SCRIPT="$script" PAM_DESKTOP_STATE_DIR="$state/s" PAM_DESKTOP_DATA_DIR="$state/s/data" \
  PAM_DESKTOP_CACHE_DIR="$state/s/cache" PAM_DESKTOP_WINDOW=1400x860 "$host" run "$app" > "$state/log" 2>&1 &
app_pid=$!
wait "$tracer" || { echo "dtrace failed:"; cat "$state/dtrace.err"; }
wait "$app_pid" || true
grep -q "pam-desktop script: passed" "$state/log" || { echo "run did not pass:"; tail -5 "$state/log"; }
rm -rf "$state"
