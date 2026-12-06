#!/usr/bin/env bash
# Replays every trace of a corpus with the C trace driver and compares each
# output byte for byte with the Rust reference recorded from the last Rust
# release (<name>.rust.pdt next to <name>.pdt, or in REF=dir).
#   DRIVER=build/corpus/trace_driver scripts/trace/corpus.sh <corpus dir>
# Each run is capped at 2 GiB of address space (CAP_KB; 0 for sanitizer
# builds, which reserve far more) and 120 s.
set -u
T=${1:?usage: DRIVER=... corpus.sh <corpus dir>}
REF=${REF:-$T}
OUT=${OUT:-${TMPDIR:-/tmp}/pam-desktop-corpus}
DRIVER=${DRIVER:?set DRIVER to the C trace_driver}
mkdir -p "$OUT"
pass=0; total=0
for f in "$T"/*.pdt; do
  n=$(basename "$f" .pdt)
  case "$n" in *.rust) continue ;; esac
  ref=$REF/$n.rust.pdt
  [ -f "$ref" ] || continue
  total=$((total+1))
  (cap=${CAP_KB:-2097152}; [ "$cap" = 0 ] || ulimit -v "$cap"; timeout 120 "$DRIVER" "$f" "$OUT/$n.c.pdt") 2>"$OUT/$n.err"
  rc=$?
  if cmp -s "$OUT/$n.c.pdt" "$ref"; then pass=$((pass+1)); echo "PASS $n rc=$rc"; else
    line=$(LC_ALL=C cmp "$OUT/$n.c.pdt" "$ref" 2>&1 | grep -o 'line [0-9]*' | grep -o '[0-9]*')
    echo "FAIL $n rc=$rc line=$line"
  fi
done
echo "passed $pass/$total"
[ "$total" -gt 0 ] && [ "$pass" -eq "$total" ]
