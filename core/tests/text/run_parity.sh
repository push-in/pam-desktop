#!/usr/bin/env bash
# Stage 5e parity: seeded cases through the C driver and the Rust recorder.
#   run_parity.sh <driver> <recorder> <pd_keys.h> <workdir> [seed] [count]
# The environment's locale is fixed so `system_locale()` agrees on both sides.
set -euo pipefail
driver=$1 recorder=$2 keys=$3 work=$4 seed=${5:-1} count=${6:-500}
here=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$work"
python3 "$here/gen_cases.py" "$keys" "$seed" "$count" > "$work/cases.txt"
run() { env -u LC_ALL -u LC_NUMERIC LANG=pt_BR.UTF-8 "$@"; }
run "$driver" < "$work/cases.txt" > "$work/c.txt"
run "$recorder" < "$work/cases.txt" > "$work/rust.txt"
python3 "$here/compare.py" "$work/c.txt" "$work/rust.txt"
