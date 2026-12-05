#!/bin/bash
# Parity proof on a Mac: replays every trace with the Rust reference and the
# C port, then compares the captures and the event logs byte for byte (and
# the events once more with compare_events.py, which masks clock values).
#
#   tools/proof.sh <rust trace_replay> <c trace_replay> <traces dir> <out dir> [settle-ms]
#
# On a Mac without a display, build/libnoscreen.dylib is loaded into both
# replays (see replay/noscreen.m). SAN=1 builds also run here: the C replay
# then aborts on the first ASan/UBSan report.
set -u
here=$(cd "$(dirname "$0")" && pwd)
rust=$1 c=$2 traces=$3 out=$4 settle=${5:-1500}
mkdir -p "$out"
dylib=$(cd "$(dirname "$c")" && pwd)/libnoscreen.dylib
[ -f "$dylib" ] || dylib=$here/../build/libnoscreen.dylib
run() { # binary trace png events log [input]
    # perl is SIP-protected and drops DYLD_*: env sets it after the alarm.
    perl -e 'alarm 120; exec @ARGV' /usr/bin/env DYLD_INSERT_LIBRARIES="$dylib" "$1" "$2" "$3" "$settle" "${6:--}" "$4" > "$5" 2>&1
}
png=0 ev=0 evn=0 total=0
for t in "$traces"/*.pdt; do
    case $t in *.proxy.pdt) continue ;; esac
    name=$(basename "$t" .pdt)
    input=-
    [ -f "$here/inputs/$name.input" ] && input=$here/inputs/$name.input
    # A native control can be caught mid-animation (the caret's fade): a
    # trace whose capture or events differ is replayed up to twice more.
    for attempt in 1 2 3; do
        run "$rust" "$t" "$out/$name.rust.png" "$out/$name.rust.events" "$out/$name.rust.log" "$input"; rr=$?
        run "$c" "$t" "$out/$name.c.png" "$out/$name.c.events" "$out/$name.c.log" "$input"; cr=$?
        p=DIFF e=DIFF n=DIFF
        cmp -s "$out/$name.rust.png" "$out/$name.c.png" && [ -s "$out/$name.c.png" ] && p=same
        cmp -s "$out/$name.rust.events" "$out/$name.c.events" && e=same
        python3 "$here/compare_events.py" "$out/$name.rust.events" "$out/$name.c.events" > "$out/$name.cmp" 2>&1 && n=same
        [ $p = same ] && [ $n = same ] && break
        cp "$out/$name.rust.png" "$out/$name.rust.$attempt.png" 2>/dev/null
        cp "$out/$name.c.png" "$out/$name.c.$attempt.png" 2>/dev/null
    done
    total=$((total + 1))
    [ $p = same ] && png=$((png + 1))
    [ $e = same ] && ev=$((ev + 1))
    [ $n = same ] && evn=$((evn + 1))
    size=$(grep -h '^# capture' "$out/$name.c.events" | head -1)
    note=; [ $attempt -gt 1 ] && note=" (attempt $attempt)"
    echo "$name: rust=$rr c=$cr png=$p events=$e events-masked=$n ${size#\# }$note"
done
echo "PNG $png/$total, events $ev/$total, events masked $evn/$total"
