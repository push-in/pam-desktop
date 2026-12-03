#!/usr/bin/env bash
# Parity check of the presenters (stage 5c) against crates/pam-desktop-ui.
#   tests/parity/run_presenters.sh RECORDER DRIVER OUTDIR [SEEDS] [COUNT]
# Same as run.sh with gen_presenter_cases.py scripts: every presenter op line
# (results and events for PHP) plus every backend call of the flushes.
set -u
recorder=$1 driver=$2 out=$3
seeds=${4:-"1 2 3 4 5 6 7 8"}
count=${5:-200}
here=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$out"
total=0 failed=0
for seed in $seeds; do
    python3 "$here/gen_presenter_cases.py" "$here/../../include/pd_keys.h" "$seed" "$count" > "$out/pcases-$seed.txt" || exit 2
    "$recorder" < "$out/pcases-$seed.txt" > "$out/prust-$seed.txt" || { echo "seed $seed: recorder failed"; exit 2; }
    "$driver" < "$out/pcases-$seed.txt" > "$out/pc-$seed.txt" || { echo "seed $seed: driver failed"; exit 2; }
    cases=$(grep -c '^\(p_\|flush\|query\)' "$out/pcases-$seed.txt")
    total=$((total + cases))
    if grep -q PANIC "$out/prust-$seed.txt"; then
        echo "seed $seed: recorder panicked"
    fi
    if cmp -s "$out/prust-$seed.txt" "$out/pc-$seed.txt"; then
        echo "seed $seed: $cases ops identical ($(sha256sum < "$out/prust-$seed.txt" | cut -c1-16))"
    else
        failed=$((failed + 1))
        line=$(cmp "$out/prust-$seed.txt" "$out/pc-$seed.txt" | sed -n 's/.* \([0-9]*\)$/\1/p')
        echo "seed $seed: DIFFERENT at output line $line"
        diff <(sed -n "${line}p" "$out/prust-$seed.txt" | tr ' ' '\n') <(sed -n "${line}p" "$out/pc-$seed.txt" | tr ' ' '\n') | head -8
    fi
done
echo "presenter parity: $total ops, $failed seed(s) with differences"
[ $failed -eq 0 ]
