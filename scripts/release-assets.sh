#!/bin/sh
# Picks the release assets out of the artifacts of a release run, and only
# when each host provably comes from this run's build job:
#
#   scripts/release-assets.sh <artifacts directory> <version> <output directory>
#
# <artifacts directory> is what actions/download-artifact writes for the
# artifact IDs the build legs reported, without merge-multiple: one directory
# per artifact, named after it.
# It must hold exactly pam-desktop-<target>/ for the six targets, each with
# exactly pam-desktop-<version>-<target>.tar.gz and its .sha256. Any job of
# the run can upload an artifact (and replace one by name), so a host counts
# only if `gh attestation verify` finds a provenance attestation that
#
#   - release.yml of this repository signed (--signer-workflow),
#   - for this run's commit (--source-digest $GITHUB_SHA), and
#   - in this very run ($GITHUB_RUN_ID, any attempt): a genuine host of
#     another run or version, renamed, is refused.
#
# Only the attest job has id-token: write, so only it can make such an
# attestation, and it attests only the archives whose digests the build legs
# reported. The output directory then gets the twelve files to attach:
# each archive and a .sha256 computed here from the verified archive (it must
# match the one the build wrote). Needs gh, jq and sha256sum; reads
# GITHUB_REPOSITORY, GITHUB_RUN_ID, GITHUB_SHA, GITHUB_SERVER_URL and
# GH_TOKEN (attestations: read).

set -eu

TARGETS='x86_64-unknown-linux-gnu aarch64-unknown-linux-gnu aarch64-apple-darwin x86_64-apple-darwin x86_64-pc-windows-msvc aarch64-pc-windows-msvc'

fail()
{
    printf 'release-assets: %s\n' "$*" >&2
    exit 1
}

[ "$#" -eq 3 ] || { printf 'Usage: %s <artifacts directory> <version> <output directory>\n' "$0" >&2; exit 2; }
ARTIFACTS=$1
VERSION=${2#v}
OUTPUT=$3
printf '%s\n' "$VERSION" | grep -Eq '^[0-9]+\.[0-9]+\.[0-9]+([+-][0-9A-Za-z.-]+)?$' || fail "bad version: $2"
for variable in GITHUB_REPOSITORY GITHUB_RUN_ID GITHUB_SHA; do
    eval "value=\${$variable:-}"
    [ -n "$value" ] || fail "$variable is not set"
done
case "$GITHUB_RUN_ID" in *[!0-9]*) fail "GITHUB_RUN_ID is not a number" ;; esac
printf '%s\n' "$GITHUB_SHA" | grep -Eq '^[0-9a-f]{40}$' || fail "GITHUB_SHA is not a commit"
SERVER=${GITHUB_SERVER_URL:-https://github.com}
RUN_PREFIX="${SERVER}/${GITHUB_REPOSITORY}/actions/runs/${GITHUB_RUN_ID}/attempts/"
for tool in gh jq sha256sum; do
    command -v "$tool" >/dev/null 2>&1 || fail "$tool is required"
done
[ -d "$ARTIFACTS" ] || fail "$ARTIFACTS is not a directory"
[ ! -e "$OUTPUT" ] || [ -z "$(ls -A "$OUTPUT")" ] || fail "$OUTPUT is not empty"

# exactly the expected names, nothing else (hidden entries included)
expect_entries()
{
    directory=$1
    shift
    actual=$(cd "$directory" && ls -A | LC_ALL=C sort)
    wanted=$(printf '%s\n' "$@" | LC_ALL=C sort)
    [ "$actual" = "$wanted" ] || fail "$directory holds
$actual
instead of exactly
$wanted"
}

set --
for target in $TARGETS; do
    set -- "$@" "pam-desktop-${target}"
done
expect_entries "$ARTIFACTS" "$@"

mkdir -p "$OUTPUT"
for target in $TARGETS; do
    directory="${ARTIFACTS}/pam-desktop-${target}"
    archive="pam-desktop-${VERSION}-${target}.tar.gz"
    [ -d "$directory" ] && [ ! -L "$directory" ] || fail "$directory is not a directory"
    expect_entries "$directory" "$archive" "${archive}.sha256"
    for file in "$directory/$archive" "$directory/${archive}.sha256"; do
        [ -f "$file" ] && [ ! -L "$file" ] || fail "$file is not a regular file"
    done

    if ! verified=$(gh attestation verify "$directory/$archive" \
        --repo "$GITHUB_REPOSITORY" \
        --signer-workflow "${GITHUB_REPOSITORY}/.github/workflows/release.yml" \
        --source-digest "$GITHUB_SHA" \
        --format json); then
        fail "$archive has no provenance attestation of release.yml for ${GITHUB_SHA}"
    fi
    cp "$directory/$archive" "$OUTPUT/$archive"
    digest=$(sha256sum "$OUTPUT/$archive" | cut -d ' ' -f 1)
    # The attest job attests every host of the run, so the digest alone also
    # accepts another target's genuine host renamed into this slot: the
    # attestation must name this very file with this digest.
    printf '%s' "$verified" | jq -e --arg prefix "$RUN_PREFIX" --arg name "$archive" --arg digest "$digest" \
        'any(.[]; ((.verificationResult.signature.certificate.runInvocationURI // "") | startswith($prefix))
            and any(.verificationResult.statement.subject[]?; .name == $name and .digest.sha256 == $digest))' \
        >/dev/null || fail "$archive was not attested by this run (${RUN_PREFIX}*) under its own name"
    printf '%s  %s\n' "$digest" "$archive" >"$OUTPUT/${archive}.sha256"
    cmp -s "$OUTPUT/${archive}.sha256" "$directory/${archive}.sha256" ||
        fail "${archive}.sha256 from the build does not match the archive"
    printf 'release-assets: %s attested by run %s\n' "$archive" "$GITHUB_RUN_ID"
done

set --
for target in $TARGETS; do
    set -- "$@" "pam-desktop-${VERSION}-${target}.tar.gz" "pam-desktop-${VERSION}-${target}.tar.gz.sha256"
done
expect_entries "$OUTPUT" "$@"
