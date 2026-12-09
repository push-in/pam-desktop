#!/usr/bin/env bash
# Builds a new application (the `pam-desktop init` skeleton) with a PAM
# runtime as its PHP and opens what it ships the way its user would: no PAM,
# no PHP on PATH and an empty HOME. Each artifact must open its window, take
# three clicks and format a price with intl (the ICU data travels with it):
#
#   - the directory bundle;
#   - the portable archive, installed by its install.sh;
#   - the .deb, unpacked (its /opt/<applicationId>).
#
#   scripts/e2e-pam-bundle.sh [--isolate] <pam-root>
#
# <pam-root> is an unpacked PAM release (bin/pam-run, bin/pam, lib, share).
# The application installs the files of this working tree that git tracks
# or would (a Composer path repository, as scripts/e2e-setup.sh does, minus
# build output) and the build ships PAM_DESKTOP_HOST (default:
# build/pam-desktop). --isolate moves <pam-root> aside while the artifacts
# run, so nothing they load can come from it (CI: a scratch copy).
#
# Linux only; a private virtual display when DISPLAY is not set.
set -euo pipefail

isolate=0
if [ "${1:-}" = --isolate ]; then
    isolate=1
    shift
fi
if [ $# -ne 1 ] || [ ! -x "$1/bin/pam-run" ]; then
    echo "usage: scripts/e2e-pam-bundle.sh [--isolate] <pam-root>  (an unpacked PAM release)" >&2
    exit 64
fi
root=$(cd "$(dirname "$0")/.." && pwd)
runtime=$(cd "$1" && pwd)
host=${PAM_DESKTOP_HOST:-$root/build/pam-desktop}
host=$(cd "$(dirname "$host")" && pwd)/$(basename "$host")
[ -x "$host" ] || { echo "e2e-pam-bundle: no host at $host (make, or set PAM_DESKTOP_HOST)" >&2; exit 66; }

work=$(mktemp -d "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/pam-bundle.XXXXXX")
xvfb=
# shellcheck disable=SC2329 # the EXIT trap runs it
cleanup() {
    [ -z "$xvfb" ] || kill "$xvfb" 2>/dev/null || true
    [ ! -d "$runtime.isolated" ] || mv "$runtime.isolated" "$runtime"
    rm -rf "$work"
}
trap cleanup EXIT

# `pam` on PATH as the PAM installer links it.
mkdir -p "$work/bin" "$work/home"
ln -s "$runtime/bin/pam-run" "$work/bin/pam"
export PATH="$work/bin:$PATH"
echo "e2e-pam-bundle: $(pam --version) from $runtime"

# The package as Composer would install it: no host build, no caches.
framework=$work/framework
mkdir -p "$framework"
git -C "$root" ls-files -z --cached --others --exclude-standard -- ':(exclude)target' |
    (cd "$root" && tar --null -T - -cf -) | tar -C "$framework" -xf -
app=$work/app
pam "$root/packages/desktop/bin/pam-desktop" init "$app" --name "PAM bundle" --id com.example.pam-bundle >/dev/null
pam composer config --working-dir="$app" repositories.framework \
    "{\"type\": \"path\", \"url\": \"$framework\", \"options\": {\"symlink\": true, \"versions\": {\"pushinbr/pam-desktop\": \"2.99.0\"}}}"
pam composer update --working-dir="$app" --no-interaction --no-progress --quiet
cat > "$work/clicks.json" <<'JSON'
[
    {"wait": "#home-increment"},
    {"click": "#home-increment"},
    {"click": "#home-increment"},
    {"click": "#home-increment"},
    {"expect": "3 clicks"}
]
JSON
cat > "$work/intl.php" <<'PHP'
<?php
$price = (new NumberFormatter('pt_BR', NumberFormatter::CURRENCY))->formatCurrency(1234.5, 'BRL');
echo intl_get_error_code(), ' ', str_replace("\u{a0}", ' ', (string) $price), "\n";
PHP

(cd "$app" && PAM_DESKTOP_HOST="$host" pam desktop build --output "$work/out" --format directory --format portable --format deb)
bundle=$(find "$work/out" -mindepth 1 -maxdepth 1 -type d -name '*-linux-*')
launcher=$(sed -n 's/^ *"launcher": "\(.*\)",$/\1/p' "$bundle/manifest.json")
du -sh "$bundle" "$work"/out/*.tar.gz "$work"/out/*.deb

if [ "$(uname -s)" = Linux ] && [ -z "${DISPLAY:-}" ]; then
    number=$(mktemp)
    Xvfb -displayfd 3 -screen 0 1280x1024x24 -nolisten tcp 3>"$number" >/dev/null 2>&1 &
    xvfb=$!
    for _ in $(seq 1 50); do [ -s "$number" ] && break; sleep 0.1; done
    DISPLAY=:$(head -n 1 "$number")
    export DISPLAY
    rm -f "$number"
fi

# The portable archive, installed into the empty HOME by its own script;
# the .deb, unpacked.
mkdir -p "$work/portable" "$work/deb"
tar -xzf "$work"/out/*.tar.gz -C "$work/portable"
env -i HOME="$work/home" PATH=/usr/bin:/bin sh "$work"/portable/*/install.sh
dpkg-deb -x "$work"/out/*.deb "$work/deb"
installed="$work/home/.local/bin/$(basename "$launcher")"
unpacked="$work/deb/opt/com.example.pam-bundle/$launcher"

if [ "$isolate" = 1 ]; then
    mv "$runtime" "$runtime.isolated"
fi
failed=0
for artifact in "$bundle/$launcher" "$installed" "$unpacked"; do
    log=$(mktemp)
    status=0
    env -i HOME="$work/home" PATH=/usr/bin:/bin LANG=C.UTF-8 DISPLAY="$DISPLAY" XAUTHORITY="${XAUTHORITY:-}" \
        XDG_RUNTIME_DIR="$work/home/run" PAM_DESKTOP_SCRIPT="$work/clicks.json" \
        timeout 60 "$artifact" >"$log" 2>&1 || status=$?
    php=$(dirname "$(readlink -f "$artifact")")/pam-desktop-php
    price=$(env -i HOME="$work/home" PATH=/usr/bin:/bin "$php" "$work/intl.php" 2>&1 || true)
    if [ "$status" = 0 ] && grep -q '^pam-desktop script: passed$' "$log" && [ "$price" = '0 R$ 1.234,50' ]; then
        echo "e2e-pam-bundle: $artifact: passed (3 clicks; intl: $price)"
    else
        failed=1
        echo "e2e-pam-bundle: $artifact: FAILED (exit $status; intl: $price)"
        sed 's/^/    /' "$log"
    fi
    rm -f "$log"
done
exit "$failed"
