#!/bin/sh
# Checks scripts/package-host.sh on a copy of the repository's license files:
# the archive carries LICENSE, LICENSE-APACHE, NOTICE and one licenses/ file
# per vendored library, packing is reproducible, and a vendored directory or
# license file the list does not account for stops it.
#
#   scripts/test-package-host.sh

set -eu

ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd -P)
WORK=$(mktemp -d "${TMPDIR:-/tmp}/pam-desktop-package-test.XXXXXX")
trap 'rm -rf -- "$WORK"' EXIT HUP INT TERM

fail()
{
    printf 'test-package-host: %s\n' "$*" >&2
    exit 1
}

# A copy with the script, the list, the top-level documents and every
# vendored directory (only its license files: that is all the script reads).
COPY="${WORK}/repo"
mkdir -p "${COPY}/scripts"
cp "${ROOT}/scripts/package-host.sh" "${ROOT}/scripts/third-party-licenses.txt" "${COPY}/scripts/"
cp "${ROOT}/LICENSE" "${ROOT}/LICENSE-APACHE" "${ROOT}/NOTICE" "${COPY}/"
for directory in "${ROOT}"/core/vendor/* "${ROOT}"/host/vendor/* "${ROOT}"/host/modules/*/vendor/*; do
    [ -d "$directory" ] || continue
    relative=${directory#"${ROOT}/"}
    mkdir -p "${COPY}/${relative}"
    for file in "$directory"/LICEN[CS]E* "$directory"/COPYING*; do
        [ ! -f "$file" ] || cp "$file" "${COPY}/${relative}/"
    done
done
printf 'host\n' >"${WORK}/pam-desktop"

pack()
{
    SOURCE_DATE_EPOCH=1700000000 sh "${COPY}/scripts/package-host.sh" "${WORK}/pam-desktop" "$1" 2.4.4 x86_64-unknown-linux-gnu
}

pack "${WORK}/one" >/dev/null
pack "${WORK}/two" >/dev/null
cmp -s "${WORK}"/one/*.tar.gz "${WORK}"/two/*.tar.gz || fail 'two packs of the same binary differ'

PREFIX=pam-desktop-2.4.4-x86_64-unknown-linux-gnu
LISTING=$(tar -tzf "${WORK}"/one/*.tar.gz | sed "s|^${PREFIX}/||" | grep -v -e '/$' -e '^$' | LC_ALL=C sort)
EXPECTED=$(
    printf '%s\n' LICENSE LICENSE-APACHE NOTICE bin/pam-desktop
    grep -v '^[[:space:]]*#' "${ROOT}/scripts/third-party-licenses.txt" | awk 'NF && $3 != "-" { print "licenses/" $3 }'
)
EXPECTED=$(printf '%s\n' "$EXPECTED" | LC_ALL=C sort -u)
[ "$LISTING" = "$EXPECTED" ] || fail "unexpected archive contents:
${LISTING}
expected:
${EXPECTED}"
for name in libssh2-COPYING mbedtls-LICENSE ryu-LICENSE-Apache2 monocypher-LICENCE.md; do
    printf '%s\n' "$LISTING" | grep -qxF "licenses/${name}" || fail "licenses/${name} is not packed"
done

expect_refusal()
{
    what=$1
    message=$2
    if output=$(pack "${WORK}/refused" 2>&1); then
        fail "${what}: packed anyway"
    fi
    printf '%s\n' "$output" | grep -qF "$message" || fail "${what}: unexpected message: ${output}"
}

mkdir "${COPY}/host/vendor/newlib"
expect_refusal 'an unlisted vendored directory' 'Vendored host/vendor/newlib has no entry in scripts/third-party-licenses.txt'
rmdir "${COPY}/host/vendor/newlib"

mv "${COPY}/host/modules/ssh/vendor/libssh2/COPYING" "${WORK}/COPYING"
expect_refusal 'a missing license file' 'License file host/modules/ssh/vendor/libssh2/COPYING is missing.'
mv "${WORK}/COPYING" "${COPY}/host/modules/ssh/vendor/libssh2/COPYING"

printf 'changed\n' >>"${COPY}/host/modules/ssh/vendor/monocypher/LICENCE.md"
expect_refusal 'two different files under one name' 'licenses/monocypher-LICENCE.md: host/modules/ssh/vendor/monocypher/LICENCE.md differs'

rm "${COPY}/LICENSE-APACHE"
expect_refusal 'a missing LICENSE-APACHE' 'Missing LICENSE-APACHE'

printf 'package-host: archive contents, reproducibility and 4 refusals ok\n'
