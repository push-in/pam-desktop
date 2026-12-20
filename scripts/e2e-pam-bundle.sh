#!/usr/bin/env bash
# Builds a new application (the `pam-desktop init` skeleton) with a PAM
# runtime as its PHP and opens what it ships the way its user would: no PAM,
# no PHP on PATH and an empty HOME. Each artifact must open its window, take
# three clicks, format a price with intl (the ICU data travels with it) and
# write an AVIF image with the libavif it ships:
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
# The app names GD, so the build keeps it where it is a shared extension
# (PAM 2.2.28 and older), and the AVIF check below has imageavif().
cat > "$app/src/Lib/Thumbnail.php" <<'PHP'
<?php

declare(strict_types=1);

namespace App\Lib;

final class Thumbnail
{
    public static function avif(): bool
    {
        return imageavif(imagecreatetruecolor(8, 8), null);
    }
}
PHP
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

# AVIF is opened by the engine on first use, from the bundle's runtime/php/lib
# (#613): `ldd` does not list it, and a bundle without it aborts the app on
# a system with no libavif of that version.
cat > "$work/avif.php" <<'PHP'
<?php
ob_start();
$written = imageavif(imagecreatetruecolor(8, 8));
echo ($written && ob_get_clean() !== '') ? 'written' : 'not written', "\n";
PHP
avif=$(find "$runtime/lib" -maxdepth 1 -name 'libavif.so.*' -exec basename {} \; 2>/dev/null | head -n 1)

(cd "$app" && PAM_DESKTOP_HOST="$host" pam desktop build --output "$work/out" --format directory --format portable --format deb)
bundle=$(find "$work/out" -mindepth 1 -maxdepth 1 -type d -name '*-linux-*')
launcher=$(sed -n 's/^ *"launcher": "\(.*\)",$/\1/p' "$bundle/manifest.json")
du -sh "$bundle" "$work"/out/*.tar.gz "$work"/out/*.deb

# The runtime's license and third-party notices travel with it (#614):
# in the portable archive and the .deb, equal to the runtime's.
if [ -f "$runtime/share/pam/THIRD-PARTY-NOTICES" ]; then
    for notices in "$runtime/share/pam/THIRD-PARTY-NOTICES:THIRD-PARTY-NOTICES" "$runtime/LICENSE:LICENSE"; do
        source_file=${notices%%:*}
        name=${notices##*:}
        tar -xzOf "$work"/out/*.tar.gz --wildcards "*/runtime/php/share/pam/$name" | cmp -s - "$source_file" \
            || { echo "e2e-pam-bundle: the portable archive has no runtime/php/share/pam/$name equal to the runtime's" >&2; exit 1; }
        dpkg-deb --fsys-tarfile "$work"/out/*.deb | tar -xOf - --wildcards "*/runtime/php/share/pam/$name" | cmp -s - "$source_file" \
            || { echo "e2e-pam-bundle: the .deb has no runtime/php/share/pam/$name equal to the runtime's" >&2; exit 1; }
    done
    echo "e2e-pam-bundle: the license and the third-party notices of $(pam --version) are in the portable archive and the .deb"
fi

if [ "$(uname -s)" = Linux ] && [ -z "${DISPLAY:-}" ]; then
    # shellcheck source=scripts/lib/virtual-display.sh
    . "$root/scripts/lib/virtual-display.sh"
    start_virtual_display 1280x1024x24 || exit 1
    xvfb=$VIRTUAL_DISPLAY_PID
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
    image="no libavif in this PAM"
    if [ -n "$avif" ]; then
        # The engine is the dynamic executable: the dynamic loader names the file it opened.
        env -i HOME="$work/home" PATH=/usr/bin:/bin LD_DEBUG=libs "$php" "$work/avif.php" >"$work/avif.log" 2>&1 || true
        loaded=$(sed -n "s|.*calling init: \(.*/$avif\)\$|\1|p" "$work/avif.log")
        [ -z "$loaded" ] || loaded=$(readlink -f "${loaded%%$'\n'*}" 2>/dev/null || true)
        shipped=$(dirname "$(dirname "$php")")
        case "$loaded" in
            "$shipped"/*) image="$(grep -x -e written -e 'not written' "$work/avif.log" || echo 'no result'), $avif from the bundle" ;;
            *) image="$avif from ${loaded:-nowhere}, not from $shipped: $({ grep -v -e '^ *[0-9]*:' "$work/avif.log" || true; } | tail -n 3 | tr '\n' ' ')" ;;
        esac
    fi
    if [ "$status" = 0 ] && grep -q '^pam-desktop script: passed$' "$log" && [ "$price" = '0 R$ 1.234,50' ] \
        && { [ -z "$avif" ] || [ "$image" = "written, $avif from the bundle" ]; }; then
        echo "e2e-pam-bundle: $artifact: passed (3 clicks; intl: $price; avif: $image)"
    else
        failed=1
        echo "e2e-pam-bundle: $artifact: FAILED (exit $status; intl: $price; avif: $image)"
        sed 's/^/    /' "$log"
    fi
    rm -f "$log"
done
exit "$failed"
