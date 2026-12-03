#!/usr/bin/env bash
# Parity check of core/ against crates/pam-desktop-ui.
#   tests/parity/run.sh RECORDER DRIVER OUTDIR [SEEDS] [COUNT]
# RECORDER: the built recorder (recorder/, cargo build --release --offline)
# DRIVER:   build/parity_driver (make parity)
# Writes cases-<seed>.txt, rust-<seed>.txt and c-<seed>.txt to OUTDIR and
# fails on the first seed whose outputs differ (first differing line shown).
set -u
recorder=$1 driver=$2 out=$3
seeds=${4:-"1 2 3 4 5 6 7 8"}
count=${5:-3000}
here=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$out"
total=0 failed=0
for seed in $seeds; do
    python3 "$here/gen_cases.py" "$here/../../include/pd_keys.h" "$seed" "$count" > "$out/cases-$seed.txt" || exit 2
    "$recorder" < "$out/cases-$seed.txt" > "$out/rust-$seed.txt" || { echo "seed $seed: recorder failed"; exit 2; }
    "$driver" < "$out/cases-$seed.txt" > "$out/c-$seed.txt" || { echo "seed $seed: driver failed"; exit 2; }
    cases=$(grep -cv '^\(m \|apply\|flush\|query\|changes\|endscene\|layer_override\|text_painted\|motion\|style_overlay\|backdrop\|fill_composited\|overlays\|passive\|window_roots\|host_overlays\|pointer_root\|scroll_offset\|synthetic\|remove_synthetic\|set_prop\|synthetic_frame\|invalidate_all\|touch\|clear\|environment\)' "$out/cases-$seed.txt")
    total=$((total + cases))
    if cmp -s "$out/rust-$seed.txt" "$out/c-$seed.txt"; then
        echo "seed $seed: $cases cases identical ($(sha256sum < "$out/rust-$seed.txt" | cut -c1-16))"
    else
        failed=$((failed + 1))
        line=$(cmp "$out/rust-$seed.txt" "$out/c-$seed.txt" | sed -n 's/.* \([0-9]*\)$/\1/p')
        echo "seed $seed: DIFFERENT at output line $line"
        diff <(sed -n "${line}p" "$out/rust-$seed.txt" | tr ' ' '\n') <(sed -n "${line}p" "$out/c-$seed.txt" | tr ' ' '\n') | head -8
    fi
done
echo "parity: $((${#seeds} > 0 ? total : 0)) cases, $failed seed(s) with differences"
[ $failed -eq 0 ]
