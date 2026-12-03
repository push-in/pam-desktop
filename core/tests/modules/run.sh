#!/usr/bin/env bash
# Stage 5h parity: seeded cases through the C driver and the Rust recorder.
#   run.sh <driver> <recorder> <workdir> [seeds] [count]
# Prints passed/total per seed and the first divergent case. The locale
# variables are fixed so both sides see the same process locale.
set -uo pipefail
driver=$1 recorder=$2 work=$3 seeds=${4:-"1 2 3 4"} count=${5:-400}
here=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$work"
run() { env -u LC_ALL -u LC_NUMERIC -u TZ LANG=pt_BR.UTF-8 "$@"; }
failed=0
for seed in $seeds; do
    python3 "$here/gen_cases.py" "$seed" "$count" > "$work/cases-$seed.txt" || exit 2
    run "$recorder" "$work/rust-work" < "$work/cases-$seed.txt" > "$work/rust-$seed.txt" || { echo "seed $seed: recorder failed"; exit 2; }
    run "$driver" "$work/c-work" < "$work/cases-$seed.txt" > "$work/c-$seed.txt" || { echo "seed $seed: driver failed"; exit 2; }
    echo -n "seed $seed: "
    python3 "$here/compare.py" "$work/c-$seed.txt" "$work/rust-$seed.txt" || failed=$((failed + 1))
done
[ $failed -eq 0 ]
