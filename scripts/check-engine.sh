#!/bin/sh
# Fails when engine/ differs from the copy recorded in engine/UPSTREAM
# (the engine is pam-native's: change it there and copy it again).
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd -P)
cd "$ROOT/engine"
expected=$(sed -n 's/^tree-sha256: //p' UPSTREAM)
actual=$(find . -type f ! -name UPSTREAM ! -path './build*' | LC_ALL=C sort | xargs sha256sum | sha256sum | cut -d' ' -f1)
if [ "$expected" != "$actual" ]; then
    printf 'engine/ differs from engine/UPSTREAM (expected %s, got %s)\n' "$expected" "$actual" >&2
    exit 1
fi
printf 'engine/ matches engine/UPSTREAM (%s)\n' "$actual"
