#!/usr/bin/env bash
# Stage 5f parity (images, drawings, media, web views, canvas, backdrop):
#   tests/parity/run_media.sh RECORDER DRIVER OUTDIR [SEEDS] [COUNT]
# Both sides run against a fresh copy of the same sandbox (PD_MEDIA_SANDBOX,
# printed paths match) and must print identical outputs.
set -u
recorder=$1 driver=$2 out=$3
seeds=${4:-"1 2 3 4 5 6 7 8"}
count=${5:-1000}
here=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$out"
out=$(cd "$out" && pwd)
export PD_MEDIA_SANDBOX="$out/sandbox"
sandbox() {
    rm -rf "$PD_MEDIA_SANDBOX"
    mkdir -p "$PD_MEDIA_SANDBOX/data/pam-files/dir" "$PD_MEDIA_SANDBOX/assets"
    printf 'PNGDATA' > "$PD_MEDIA_SANDBOX/data/pam-files/a.png"
    printf 'MP4DATA' > "$PD_MEDIA_SANDBOX/data/pam-files/clip.mp4"
    printf 'LOGO' > "$PD_MEDIA_SANDBOX/assets/logo.png"
    printf 'CLIP' > "$PD_MEDIA_SANDBOX/assets/clip.mp4"
}
total=0 failed=0
for seed in $seeds; do
    python3 "$here/gen_media_cases.py" "$here/../../include/pd_keys.h" "$seed" "$count" > "$out/mcases-$seed.txt" || exit 2
    sandbox
    "$recorder" < "$out/mcases-$seed.txt" > "$out/mrust-$seed.txt" || { echo "seed $seed: recorder failed"; exit 2; }
    sandbox
    "$driver" < "$out/mcases-$seed.txt" > "$out/mc-$seed.txt" || { echo "seed $seed: driver failed"; exit 2; }
    functions=$(grep -c '^m[a-z]\+ ' "$out/mcases-$seed.txt")
    ops=$(sed -n '/^media$/,/^endmedia$/p' "$out/mcases-$seed.txt" | grep -cv '^\(m \|media\|endmedia\)')
    total=$((total + functions + ops))
    if cmp -s "$out/mrust-$seed.txt" "$out/mc-$seed.txt"; then
        echo "seed $seed: $functions function cases + $ops controller ops identical ($(sha256sum < "$out/mrust-$seed.txt" | cut -c1-16))"
    else
        failed=$((failed + 1))
        line=$(cmp "$out/mrust-$seed.txt" "$out/mc-$seed.txt" | sed -n 's/.* \([0-9]*\)$/\1/p')
        echo "seed $seed: DIFFERENT at output line $line"
        diff <(sed -n "${line}p" "$out/mrust-$seed.txt" | tr ' ' '\n') <(sed -n "${line}p" "$out/mc-$seed.txt" | tr ' ' '\n') | head -8
    fi
done
rm -rf "$PD_MEDIA_SANDBOX"
echo "media parity: $total cases, $failed seed(s) with differences"
[ $failed -eq 0 ]
