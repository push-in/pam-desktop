#!/usr/bin/env bash
# Recorded parity fixtures for stage 5h (modules/ and chrome/), checkable
# without building the Rust recorders.
#   fixtures.sh check <suite> <driver> <workdir>    C driver output vs <suite>/fixtures.sha256
#   fixtures.sh record <suite> <recorder> <workdir> rewrite the seed lines from the Rust recorder
# <suite> is modules or chrome. Cases come from <suite>/gen_cases.py with the
# seeds and count in the file; the cases hash is checked first, so a changed
# generator or Python shows up as such and not as a driver divergence.
set -uo pipefail
mode=$1 suite=$2 program=$3 work=$4
here=$(cd "$(dirname "$0")" && pwd)
file="$here/$suite/fixtures.sha256"
mkdir -p "$work"
# Masked, in the recorded hashes too: the system module's probe (battery,
# network) answers what the machine has, and how far a running download got
# (bytesWritten while state is 1) depends on the clock.
mask_probe='s/^\(a [0-9]* [0-9]* x\)[0-9a-f]*626174746572794c6576656c[0-9a-f]*$/\1(probe)/; s/62797465735772697474656e02[0-9a-f]\{16\}\(050073746174650201\)/62797465735772697474656e02(running)\1/g'
run() {
    if [ "$suite" = modules ]; then
        rm -rf "$work/sandbox"
        env -u LC_ALL -u LC_NUMERIC -u TZ LANG=pt_BR.UTF-8 "$program" "$work/sandbox" | sed "$mask_probe"
    else
        # The fixed-pitch family is the system's (PD_MONOSPACE, as in Rust's
        # chrome.rs): Menlo on macOS, Consolas on Windows; recorded on Linux.
        "$program" 2>/dev/null | sed 's/ s4d656e6c6f / s6d6f6e6f7370616365 /g; s/ s436f6e736f6c6173 / s6d6f6e6f7370616365 /g'
    fi
}
# The modules' `tz` cases with TZ unset read the system zone (/etc/localtime),
# and the Rust recorder ran on a machine in America/Sao_Paulo.
if [ "$suite" = modules ] && [ "$mode" = check ]; then
    zone=$(readlink /etc/localtime 2>/dev/null || true)
    case $zone in
    */zoneinfo/America/Sao_Paulo) ;;
    *) echo "modules fixtures: recorded with /etc/localtime -> America/Sao_Paulo, this machine has '${zone:-none}'"; exit 2 ;;
    esac
fi
count=$(sed -n 's/^# count \([0-9]*\)$/\1/p' "$file")
seeds=$(sed -n 's/^seed \([0-9]*\) .*/\1/p' "$file")
if [ "$mode" = record ]; then
    grep '^#' "$file" > "$work/header"
    cp "$work/header" "$file"
fi
failed=0
for seed in $seeds; do
    python3 "$here/$suite/gen_cases.py" "$seed" "$count" > "$work/cases-$seed.txt" || exit 2
    cases=$(sha256sum < "$work/cases-$seed.txt" | cut -d' ' -f1)
    # How far a download got when the next call reads its progress depends on
    # the machine's speed (slow sanitizer builds): a differing seed runs again.
    for attempt in 1 2 3; do
        run < "$work/cases-$seed.txt" > "$work/out-$seed.txt" || { echo "seed $seed: $program failed"; exit 2; }
        [ "$suite" != modules ] || grep -q . "$work/out-$seed.txt" || { echo "seed $seed: $program wrote nothing"; exit 2; }
        output=$(sha256sum < "$work/out-$seed.txt" | cut -d' ' -f1)
        [ "$mode" = record ] && break
        line=$(grep "^seed $seed " "$file")
        want_cases=$(echo "$line" | cut -d' ' -f4) want_output=$(echo "$line" | cut -d' ' -f6)
        [ "$cases" != "$want_cases" ] || [ "$output" = "$want_output" ] && break
        cp "$work/out-$seed.txt" "$work/out-$seed.$attempt.txt"
    done
    if [ "$mode" = record ]; then
        echo "seed $seed cases $cases output $output" >> "$file"
        continue
    fi
    note=; [ $attempt -gt 1 ] && note=" (attempt $attempt)"
    if [ "$cases" != "$want_cases" ]; then
        echo "seed $seed: cases differ (generator or Python changed)"; failed=$((failed + 1))
    elif [ "$output" != "$want_output" ]; then
        echo "seed $seed: output differs"; failed=$((failed + 1))
    else
        echo "seed $seed: ok$note"
    fi
done
[ $failed -eq 0 ]
