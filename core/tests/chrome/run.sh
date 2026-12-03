#!/usr/bin/env bash
# Stage 5h chrome parity: seeded cases through the C driver and the Rust recorder.
#   run.sh <driver> <recorder> <workdir> [seeds] [count]
# Prints passed/total per seed and the first divergent case.
set -uo pipefail
driver=$1 recorder=$2 work=$3 seeds=${4:-"1 2 3 4"} count=${5:-300}
here=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$work"
failed=0
for seed in $seeds; do
    python3 "$here/gen_cases.py" "$seed" "$count" > "$work/cases-$seed.txt" || exit 2
    "$recorder" < "$work/cases-$seed.txt" > "$work/rust-$seed.txt" 2>/dev/null || { echo "seed $seed: recorder failed"; exit 2; }
    "$driver" < "$work/cases-$seed.txt" > "$work/c-$seed.txt" 2>/dev/null || { echo "seed $seed: driver failed"; exit 2; }
    echo -n "seed $seed: "
    python3 "$here/compare.py" "$work/c-$seed.txt" "$work/rust-$seed.txt" || failed=$((failed + 1))
done
[ $failed -eq 0 ]
