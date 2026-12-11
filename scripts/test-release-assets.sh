#!/bin/sh
# Tests scripts/release-assets.sh with a stand-in `gh` (the attestation API
# needs a real release run) and checks that release.yml's publish job uses it.

set -eu

ROOT=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
SCRIPT="$ROOT/scripts/release-assets.sh"
WORK=$(mktemp -d "${TMPDIR:-/tmp}/pam-desktop-release-assets.XXXXXX")
trap 'rm -rf -- "$WORK"' EXIT HUP INT TERM
VERSION=9.8.7
TARGETS=$(sed -n "s/^TARGETS='\(.*\)'$/\1/p" "$SCRIPT")
[ -n "$TARGETS" ]
export GITHUB_REPOSITORY=push-in/pam-desktop GITHUB_RUN_ID=4242 GITHUB_SERVER_URL=https://github.com
export GITHUB_SHA=0123456789abcdef0123456789abcdef01234567
RUN_URI="https://github.com/push-in/pam-desktop/actions/runs/4242/attempts/1"
failures=0

# gh attestation verify <file> ...: prints $STUB/<file name>.json, or fails
# like gh does for a file without attestation; records its arguments.
mkdir -p "$WORK/bin"
cat >"$WORK/bin/gh" <<'STUB'
#!/bin/sh
[ "$1 $2" = "attestation verify" ] || exit 64
printf '%s\n' "$*" >>"$STUB/calls"
file=$(basename "$3")
[ -f "$STUB/$file.json" ] || { echo "no attestations found for $file" >&2; exit 1; }
cat "$STUB/$file.json"
STUB
chmod +x "$WORK/bin/gh"
PATH="$WORK/bin:$PATH"

# attest <archive> <run URI> [<subject name>]: what gh prints for the archive,
# an attestation of that run whose subject is the archive's digest under its
# own file name unless another one is given
attest()
{
    digest=$(sha256sum "$1" | cut -d ' ' -f 1)
    printf '[{"verificationResult":{"signature":{"certificate":{"runInvocationURI":"%s"}},"statement":{"subject":[{"name":"%s","digest":{"sha256":"%s"}}]}}}]\n' \
        "$2" "${3:-$(basename "$1")}" "$digest" >"$STUB/$(basename "$1").json"
}

# a complete, attested set of artifacts in $WORK/<case>
fixture()
{
    CASE="$WORK/$1"
    STUB="$CASE/stub"
    export STUB
    mkdir -p "$STUB"
    for target in $TARGETS; do
        directory="$CASE/artifacts/pam-desktop-${target}"
        archive="pam-desktop-${VERSION}-${target}.tar.gz"
        mkdir -p "$directory"
        printf 'host %s\n' "$target" | gzip -n >"$directory/$archive"
        (cd "$directory" && sha256sum "$archive" >"${archive}.sha256")
        attest "$directory/$archive" "$RUN_URI"
    done
}

run()
{
    "$SCRIPT" "$CASE/artifacts" "$VERSION" "$CASE/release" >"$CASE/out" 2>&1
}

passes()
{
    if run; then :; else
        printf 'FAIL %s: refused\n' "$1"; sed 's/^/  /' "$CASE/out"; failures=$((failures + 1))
    fi
}

refuses()
{
    if run; then
        printf 'FAIL %s: accepted\n' "$1"; failures=$((failures + 1))
    elif ! grep -q -- "$2" "$CASE/out"; then
        printf 'FAIL %s: refused without "%s"\n' "$1" "$2"; sed 's/^/  /' "$CASE/out"; failures=$((failures + 1))
    else
        printf 'ok   %s\n' "$1"
    fi
}

LINUX=x86_64-unknown-linux-gnu
HOST="pam-desktop-${VERSION}-${LINUX}.tar.gz"

fixture good
passes 'a complete attested set'
[ "$(ls "$CASE/release" | wc -l)" -eq 12 ] || { echo 'FAIL the release holds 12 files'; failures=$((failures + 1)); }
(cd "$CASE/release" && sha256sum --check --strict --quiet -- *.sha256) ||
    { echo 'FAIL the written checksums match'; failures=$((failures + 1)); }
grep -q -- "--signer-workflow push-in/pam-desktop/.github/workflows/release.yml --source-digest ${GITHUB_SHA} --format json" \
    "$STUB/calls" || { echo 'FAIL gh is asked for release.yml and this commit'; failures=$((failures + 1)); }
[ "$(wc -l <"$STUB/calls")" -eq 6 ] || { echo 'FAIL one verification per host'; failures=$((failures + 1)); }
echo 'ok   a complete attested set'

fixture intruder
printf 'evil\n' | gzip -n >"$CASE/artifacts/pam-desktop-${LINUX}/$HOST"
(cd "$CASE/artifacts/pam-desktop-${LINUX}" && sha256sum "$HOST" >"${HOST}.sha256")
rm "$STUB/$HOST.json"
refuses 'a host swapped by name (no attestation)' 'has no provenance attestation'

fixture other-run
attest "$CASE/artifacts/pam-desktop-${LINUX}/$HOST" "https://github.com/push-in/pam-desktop/actions/runs/1234/attempts/1"
refuses 'a host attested by another run' 'was not attested by this run'

fixture run-prefix
attest "$CASE/artifacts/pam-desktop-${LINUX}/$HOST" "https://github.com/push-in/pam-desktop/actions/runs/42420/attempts/1"
refuses 'a run ID that only starts like this one' 'was not attested by this run'

fixture other-repository
attest "$CASE/artifacts/pam-desktop-${LINUX}/$HOST" "https://github.com/someone/pam-desktop/actions/runs/4242/attempts/1"
refuses 'an attestation of another repository' 'was not attested by this run'

fixture rerun
attest "$CASE/artifacts/pam-desktop-${LINUX}/$HOST" "https://github.com/push-in/pam-desktop/actions/runs/4242/attempts/2"
passes 'a host built by a rerun of this run'
echo 'ok   a host built by a rerun of this run'

fixture renamed-target
# a genuine host of this run, another target's, renamed into this slot: gh
# finds its attestation by digest, under the other target's name
ARM="pam-desktop-${VERSION}-aarch64-unknown-linux-gnu.tar.gz"
cp "$CASE/artifacts/pam-desktop-aarch64-unknown-linux-gnu/$ARM" "$CASE/artifacts/pam-desktop-${LINUX}/$HOST"
(cd "$CASE/artifacts/pam-desktop-${LINUX}" && sha256sum "$HOST" >"${HOST}.sha256")
attest "$CASE/artifacts/pam-desktop-${LINUX}/$HOST" "$RUN_URI" "$ARM"
refuses "another target's host of this run under this name" 'under its own name'

fixture stale-digest
# an attestation that names the file but for other bytes
attest "$CASE/artifacts/pam-desktop-${LINUX}/$HOST" "$RUN_URI"
printf 'other\n' | gzip -n >"$CASE/artifacts/pam-desktop-${LINUX}/$HOST"
(cd "$CASE/artifacts/pam-desktop-${LINUX}" && sha256sum "$HOST" >"${HOST}.sha256")
refuses 'an attestation whose subject digest is not the file' 'under its own name'

fixture extra-artifact
mkdir -p "$CASE/artifacts/pam-desktop-evil"
printf 'x\n' >"$CASE/artifacts/pam-desktop-evil/$HOST"
refuses 'an extra artifact' 'instead of exactly'

fixture extra-file
printf 'x\n' >"$CASE/artifacts/pam-desktop-${LINUX}/pam-desktop-${VERSION}-${LINUX}.zip"
refuses 'an extra file next to a host' 'instead of exactly'

fixture hidden-file
printf 'x\n' >"$CASE/artifacts/pam-desktop-${LINUX}/.hidden"
refuses 'a hidden file next to a host' 'instead of exactly'

fixture missing-target
rm -r "$CASE/artifacts/pam-desktop-aarch64-pc-windows-msvc"
refuses 'a missing host' 'instead of exactly'

fixture other-version
mv "$CASE/artifacts/pam-desktop-${LINUX}/$HOST" "$CASE/artifacts/pam-desktop-${LINUX}/pam-desktop-9.8.6-${LINUX}.tar.gz"
refuses 'a host of another version' 'instead of exactly'

fixture checksum
printf '%064d  %s\n' 0 "$HOST" >"$CASE/artifacts/pam-desktop-${LINUX}/${HOST}.sha256"
refuses 'a checksum that does not match' 'does not match the archive'

fixture symlink
mv "$CASE/artifacts/pam-desktop-${LINUX}/$HOST" "$CASE/elsewhere.tar.gz"
ln -s "$CASE/elsewhere.tar.gz" "$CASE/artifacts/pam-desktop-${LINUX}/$HOST"
refuses 'a symbolic link' 'is not a regular file'

fixture symlinked-directory
mv "$CASE/artifacts/pam-desktop-${LINUX}" "$CASE/elsewhere"
ln -s "$CASE/elsewhere" "$CASE/artifacts/pam-desktop-${LINUX}"
refuses 'a symbolic link in place of an artifact directory' 'is not a directory'

fixture output-not-empty
mkdir -p "$CASE/release" && printf 'x\n' >"$CASE/release/pam-desktop-old.tar.gz"
refuses 'an output directory with files' 'is not empty'

# release.yml: the publish job downloads by pattern into one directory per
# artifact, runs this script, and attaches only what it wrote.
WORKFLOW="$ROOT/.github/workflows/release.yml"
publish=$(sed -n '/^  publish:/,$p' "$WORKFLOW")
check_workflow()
{
    printf '%s\n' "$publish" | grep -Eq -- "$2" ||
        { printf 'FAIL release.yml: %s\n' "$1"; failures=$((failures + 1)); return; }
    printf 'ok   release.yml: %s\n' "$1"
}
check_workflow 'downloads the hosts by pattern' 'pattern: pam-desktop-\*$'
check_workflow 'runs scripts/release-assets.sh' 'run: scripts/release-assets.sh artifacts "\$\{VERSION\}" release$'
check_workflow 'may read attestations' 'attestations: read'
check_workflow 'attaches the verified directory only' 'release/pam-desktop-\*\.tar\.gz'
check_workflow 'a tag push always attaches' "if: github.event_name != 'workflow_dispatch' \\|\\| inputs.publish$"
if printf '%s\n' "$publish" | grep -q 'merge-multiple' || printf '%s\n' "$publish" | grep -q 'dist/'; then
    echo 'FAIL release.yml: publish merges artifacts or attaches from dist/'; failures=$((failures + 1))
fi
download=$(printf '%s\n' "$publish" | grep -n 'download-artifact@' | cut -d: -f1 | head -n 1)
verify=$(printf '%s\n' "$publish" | grep -n 'run: scripts/release-assets.sh' | cut -d: -f1 | head -n 1)
attach=$(printf '%s\n' "$publish" | grep -n 'action-gh-release@' | cut -d: -f1 | head -n 1)
[ -n "$download" ] && [ -n "$verify" ] && [ -n "$attach" ] &&
    [ "$download" -lt "$verify" ] && [ "$verify" -lt "$attach" ] ||
    { echo 'FAIL release.yml: download, verify, attach in that order'; failures=$((failures + 1)); }
# the six targets the build matrix packs
matrix=$(sed -n 's/^          - target: //p' "$WORKFLOW" | LC_ALL=C sort | tr '\n' ' ')
listed=$(printf '%s\n' $TARGETS | LC_ALL=C sort | tr '\n' ' ')
[ "$matrix" = "$listed" ] ||
    { printf 'FAIL the build matrix (%s) and the script (%s) list the same targets\n' "$matrix" "$listed"; failures=$((failures + 1)); }

[ "$failures" -eq 0 ] || { printf '%s failure(s)\n' "$failures"; exit 1; }
echo 'release-assets: all checks passed'
