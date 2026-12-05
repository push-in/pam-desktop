#!/bin/sh
# Objective-C messages one host run sends, by selector (bench diagnostics,
# macOS; needs sudo):
#
#   scripts/bench/objc_count.sh <host> <app dir> <script.json> <out>
#
# DTrace waits for the next process named pam-desktop, follows it from its
# start to its exit and counts objc_msgSend and objc_msgSendSuper2 calls per
# selector (<out>: "count selector" lines). The script should end the run
# (a startup script: its first text, then exit).
set -eu
host=$1 app=$2 script=$3 out=$4
state=$(mktemp -d)
sudo dtrace -q -W pam-desktop -o "$state/raw" -n '
pid$target:libobjc.A.dylib:objc_msgSend:entry,
pid$target:libobjc.A.dylib:objc_msgSendSuper2:entry { @[copyinstr(arg1)] = count(); }
END { printa("%@d %s\n", @); }
' 2> "$state/dtrace.err" &
tracer=$!
sleep 3
PAM_DESKTOP_SCRIPT="$script" PAM_DESKTOP_STATE_DIR="$state/s" PAM_DESKTOP_DATA_DIR="$state/s/data" \
  PAM_DESKTOP_CACHE_DIR="$state/s/cache" PAM_DESKTOP_WINDOW=1400x860 "$host" run "$app" > "$state/log" 2>&1 || true
wait "$tracer" || { echo "dtrace failed:"; tail -5 "$state/dtrace.err"; }
grep -q "pam-desktop script: passed" "$state/log" || { echo "run did not pass:"; tail -5 "$state/log"; }
grep -E '^[0-9]+ ' "$state/raw" > "$out" || true
rm -rf "$state"
