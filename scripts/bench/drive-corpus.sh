#!/usr/bin/env bash
# Runs the C trace driver on every <corpus>/*.pdt into <out>/ and compares
# each output byte for byte with <expected>/<name>.pdt (the live trace
# itself, or the driver's output on another machine).
#
#   DRIVER=build/corpus/trace_driver scripts/bench/drive-corpus.sh <corpus> <out> <expected>
set -uo pipefail
corpus=$1 out=$2 expected=$3
DRIVER=${DRIVER:?set DRIVER to the C trace_driver}
mkdir -p "$out"
pass=0 total=0
for trace in "$corpus"/*.pdt; do
    name=$(basename "$trace" .pdt)
    total=$((total + 1))
    "$DRIVER" "$trace" "$out/$name.pdt" 2>"$out/$name.err"
    status=$?
    if cmp -s "$out/$name.pdt" "$expected/$name.pdt"; then
        pass=$((pass + 1)); echo "PASS $name"
    else
        echo "FAIL $name (exit $status): $(cmp "$out/$name.pdt" "$expected/$name.pdt" 2>&1 | head -1)"
        diff "$out/$name.pdt" "$expected/$name.pdt" | head -6 | cut -c1-240
    fi
done
echo "passed $pass/$total"
[ "$total" -gt 0 ] && [ "$pass" -eq "$total" ]
