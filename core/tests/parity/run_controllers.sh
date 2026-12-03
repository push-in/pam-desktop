#!/usr/bin/env bash
# Parity check of the stage 5d controllers (interaction, gestures, scrolling,
# motion, animator) against crates/pam-desktop-ui.
#   tests/parity/run_controllers.sh RECORDER DRIVER OUTDIR [SEEDS] [COUNT]
# RECORDER: the built recorder (recorder/, cargo build --release --offline)
# DRIVER:   build/parity_driver (make parity)
# COUNT sessions per seed (gen_controllers.py). Writes sessions-<seed>.txt,
# rust-<seed>.txt and c-<seed>.txt to OUTDIR; PD_ECHO=1 interleaves the
# script lines ("# ...") with the output to locate a difference.
set -u
recorder=$1 driver=$2 out=$3
seeds=${4:-"1 2 3 4 5 6 7 8"}
count=${5:-40}
here=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$out"
total=0 failed=0 first=""
for seed in $seeds; do
    python3 "$here/gen_controllers.py" "$here/../../include/pd_keys.h" "$seed" "$count" > "$out/sessions-$seed.txt" || exit 2
    "$recorder" < "$out/sessions-$seed.txt" > "$out/rust-$seed.txt" || { echo "seed $seed: recorder failed"; exit 2; }
    "$driver" < "$out/sessions-$seed.txt" > "$out/c-$seed.txt" || { echo "seed $seed: driver failed"; exit 2; }
    sessions=$(grep -c '^session$' "$out/sessions-$seed.txt")
    steps=$(grep -c -v '^\(m \|session\|endsession\)' "$out/sessions-$seed.txt")
    total=$((total + sessions))
    if grep -q '^PANIC$' "$out/rust-$seed.txt"; then
        echo "seed $seed: the recorder panicked"
    fi
    if cmp -s "$out/rust-$seed.txt" "$out/c-$seed.txt"; then
        echo "seed $seed: $sessions sessions ($steps steps) identical ($(sha256sum < "$out/rust-$seed.txt" | cut -c1-16))"
    else
        failed=$((failed + 1))
        line=$(cmp "$out/rust-$seed.txt" "$out/c-$seed.txt" | sed -n 's/.* \([0-9]*\)$/\1/p')
        echo "seed $seed: DIFFERENT at output line $line"
        [ -n "$first" ] || first="seed $seed line $line"
        diff <(sed -n "${line}p" "$out/rust-$seed.txt" | tr ' ' '\n') <(sed -n "${line}p" "$out/c-$seed.txt" | tr ' ' '\n') | head -8
    fi
done
echo "controller parity: $total sessions, $failed seed(s) with differences${first:+ (first: $first)}"
[ $failed -eq 0 ]
