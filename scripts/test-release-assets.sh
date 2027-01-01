#!/bin/sh
# Tests scripts/release-assets.sh with a stand-in `gh` (the attestation API
# needs a real release run) and checks the contract of release.yml: the
# build legs report their artifacts and digests, only attest has OIDC and
# attests only those, and the publish job verifies with this script.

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

# release.yml, job by job (the lines from "  <job>:" to the next job, without
# comments).
WORKFLOW="$ROOT/.github/workflows/release.yml"
job()
{
    sed -n '/^jobs:/,$p' "$WORKFLOW" | awk -v name="  $1:" '
        /^ *#/ { next }
        $0 == name { inside = 1; print; next }
        inside && /^  [A-Za-z0-9_-]+:/ { exit }
        inside { print }'
}
# The run: block of the step called "$2" in job "$1", unindented.
step_run()
{
    job "$1" | awk -v name="      - name: $2" '
        $0 == name { inside = 1; next }
        inside && /^      - / { exit }
        inside && /^        run: \|$/ { body = 1; next }
        inside && body { sub(/^          /, ""); print }'
}
check_job()
{
    job "$2" | grep -Eq -- "$3" ||
        { printf 'FAIL release.yml: %s\n' "$1"; failures=$((failures + 1)); return; }
    printf 'ok   release.yml: %s\n' "$1"
}
refuse_job()
{
    if job "$2" | grep -Eq -- "$3"; then
        printf 'FAIL release.yml: %s\n' "$1"; failures=$((failures + 1)); return
    fi
    printf 'ok   release.yml: %s\n' "$1"
}

# Only attest has OIDC and may attest, and it runs no code of the repository.
[ "$(grep -c 'id-token: write' "$WORKFLOW")" -eq 1 ] && [ "$(grep -c 'attestations: write' "$WORKFLOW")" -eq 1 ] ||
    { echo 'FAIL release.yml: one job has id-token and attestations: write'; failures=$((failures + 1)); }
check_job 'attest has id-token: write' attest 'id-token: write'
check_job 'attest may write attestations' attest 'attestations: write'
refuse_job 'attest checks nothing out' attest 'actions/checkout@'
refuse_job 'attest runs no script of the repository' attest 'scripts/|make'
refuse_job 'attest downloads by artifact ID, not by pattern' attest 'pattern:'
refuse_job 'attest does not trust the .sha256 of the artifacts' attest '\*\.sha256'
check_job 'attest checks the reported digests strictly' attest 'sha256sum --check --strict -- "\$\{RUNNER_TEMP\}/archives.sha256"'
check_job 'attest attests only the checked paths' attest 'subject-path: \$\{\{ steps.subjects.outputs.paths \}\}$'
check_job 'build reports the artifact ID of its upload' build 'ARTIFACT_ID: \$\{\{ steps.upload.outputs.artifact-id \}\}$'
for target in $TARGETS; do
    key=$(printf '%s' "$target" | tr - _)
    upper=$(printf '%s' "$key" | tr '[:lower:]' '[:upper:]')
    check_job "build outputs ${key}_artifact_id" build "^      ${key}_artifact_id: \\$\\{\\{ steps.report.outputs.${key}_artifact_id \\}\\}$"
    check_job "build outputs ${key}_subject" build "^      ${key}_subject: \\$\\{\\{ steps.report.outputs.${key}_subject \\}\\}$"
    check_job "attest takes the $target digest from build" attest "^      ${upper}_SUBJECT: \\$\\{\\{ needs.build.outputs.${key}_subject \\}\\}$"
    check_job "attest requires the exact name for $target" attest "check \"\\$\\{${upper}_SUBJECT\\}\" \"pam-desktop-\\$\\{VERSION\\}-${target}.tar.gz\"$"
    for downloader in attest publish; do
        check_job "$downloader downloads the $target artifact by ID" "$downloader" "artifact-ids: .*needs.build.outputs.${key}_artifact_id"
    done
done
# The attest steps take the build's outputs as data (env), never as code.
for step in 'The build legs reported their artifacts and digests' 'The downloaded archives are the ones the build legs hashed'; do
    body=$(step_run attest "$step")
    if [ -z "$body" ] || printf '%s\n' "$body" | grep -q '\${{'; then
        printf 'FAIL release.yml: attest step "%s" is missing or expands ${{ }}\n' "$step"; failures=$((failures + 1))
    fi
done

# The chain on fixture files: each build leg reports, attest checks, and an
# archive swapped by another job is refused.
CHAIN="$WORK/chain"
mkdir -p "$CHAIN/dist" "$CHAIN/tmp"
: >"$CHAIN/build-output"
report=$(step_run build 'Report the archive to attest')
id=100
for target in $TARGETS; do
    printf 'host %s\n' "$target" >"$CHAIN/dist/pam-desktop-${VERSION}-${target}.tar.gz"
    (cd "$CHAIN/dist" && ARTIFACT_ID=$id TARGET=$target VERSION=$VERSION GITHUB_OUTPUT="$CHAIN/build-output" bash -e -c "$report")
    id=$((id + 1))
done
# Without sha256sum (the macOS runners) the report falls back to shasum.
if command -v shasum >/dev/null 2>&1; then
    mkdir -p "$CHAIN/nosha"
    for tool in cut shasum perl; do
        ln -s "$(command -v "$tool")" "$CHAIN/nosha/$tool"
    done
    target=aarch64-apple-darwin
    (cd "$CHAIN/dist" && ARTIFACT_ID=1 TARGET=$target VERSION=$VERSION GITHUB_OUTPUT="$CHAIN/shasum-output" \
        PATH="$CHAIN/nosha" "$(command -v bash)" -e -c "$report")
    key=$(printf '%s' "$target" | tr - _)
    if [ "$(grep "^${key}_subject=" "$CHAIN/shasum-output")" = "$(grep "^${key}_subject=" "$CHAIN/build-output")" ]; then
        echo 'ok   release.yml: the report without sha256sum gives the same line'
    else
        echo 'FAIL release.yml: the report without sha256sum gives the same line'; failures=$((failures + 1))
    fi
fi
# Runs attest's two shell steps with the build outputs in $1 as the job env
# (KEY=value lines, the key upper-cased like the env: block of attest).
run_attest()
{
    (
        cd "$CHAIN"
        while IFS='=' read -r key value; do
            export "$(printf '%s' "$key" | tr '[:lower:]' '[:upper:]')=$value"
        done <"$1"
        rm -rf checksums
        export VERSION RUNNER_TEMP="$CHAIN/tmp" GITHUB_OUTPUT="$CHAIN/attest-output"
        : >"$GITHUB_OUTPUT"
        bash -e -c "$(step_run attest 'The build legs reported their artifacts and digests')" &&
            bash -e -c "$(step_run attest 'The downloaded archives are the ones the build legs hashed')"
    ) >"$CHAIN/log" 2>&1
}
if run_attest "$CHAIN/build-output"; then
    paths=$(sed -n '/^paths<<EOF_PATHS$/,/^EOF_PATHS$/p' "$CHAIN/attest-output" | sed '1d;$d' | LC_ALL=C sort)
    wanted=$(for target in $TARGETS; do
        printf 'dist/pam-desktop-%s-%s.tar.gz\nchecksums/pam-desktop-%s-%s.tar.gz.sha256\n' "$VERSION" "$target" "$VERSION" "$target"
    done | LC_ALL=C sort)
    sums=ok
    for target in $TARGETS; do
        archive="pam-desktop-${VERSION}-${target}.tar.gz"
        # the bytes release-assets.sh attaches (and package-host.sh writes)
        [ "$(cat "$CHAIN/checksums/${archive}.sha256")" = "$(cd "$CHAIN/dist" && sha256sum "$archive")" ] || sums=bad
    done
    if [ "$paths" = "$wanted" ] && [ "$sums" = ok ]; then
        echo 'ok   release.yml: attest accepts the reported archives and attests exactly them and their checksums'
    else
        printf 'FAIL release.yml: attest paths\n%s\n' "$paths"; failures=$((failures + 1))
    fi
else
    echo 'FAIL release.yml: attest refuses genuine archives'; cat "$CHAIN/log"; failures=$((failures + 1))
fi
attest_refuses()
{
    if run_attest "$2"; then
        printf 'FAIL release.yml: attest accepts %s\n' "$1"; failures=$((failures + 1))
    else
        printf 'ok   release.yml: attest refuses %s\n' "$1"
    fi
}
LINUX_ARCHIVE="pam-desktop-${VERSION}-x86_64-unknown-linux-gnu.tar.gz"
cp "$CHAIN/dist/$LINUX_ARCHIVE" "$CHAIN/genuine"
printf 'evil\n' >"$CHAIN/dist/$LINUX_ARCHIVE"
(cd "$CHAIN/dist" && sha256sum "$LINUX_ARCHIVE" >"${LINUX_ARCHIVE}.sha256")
attest_refuses 'an archive swapped together with its .sha256' "$CHAIN/build-output"
cp "$CHAIN/genuine" "$CHAIN/dist/$LINUX_ARCHIVE"
sed 's/^x86_64_unknown_linux_gnu_artifact_id=.*/x86_64_unknown_linux_gnu_artifact_id=/' "$CHAIN/build-output" >"$CHAIN/no-id"
attest_refuses 'a leg without an artifact ID' "$CHAIN/no-id"
# the aarch64 slot reports the x86_64 archive
x86=$(sed -n 's/^x86_64_unknown_linux_gnu_subject=//p' "$CHAIN/build-output")
sed '/^aarch64_unknown_linux_gnu_subject=/d' "$CHAIN/build-output" >"$CHAIN/renamed"
printf 'aarch64_unknown_linux_gnu_subject=%s\n' "$x86" >>"$CHAIN/renamed"
attest_refuses 'a digest reported under another target' "$CHAIN/renamed"
sed 's/^\(x86_64_unknown_linux_gnu_subject=[0-9a-f]*\)  /\1 */' "$CHAIN/build-output" >"$CHAIN/binary-mark"
attest_refuses 'a digest line in another format' "$CHAIN/binary-mark"

# The publish job downloads by artifact ID into one directory per artifact,
# runs release-assets.sh, and attaches only what it wrote.
publish=$(job publish)
check_workflow()
{
    printf '%s\n' "$publish" | grep -Eq -- "$2" ||
        { printf 'FAIL release.yml: %s\n' "$1"; failures=$((failures + 1)); return; }
    printf 'ok   release.yml: %s\n' "$1"
}
check_workflow 'publish waits for attest' '^    needs: \[.*attest.*\]$'
check_workflow 'runs scripts/release-assets.sh' 'run: scripts/release-assets.sh artifacts "\$\{VERSION\}" release$'
check_workflow 'may read attestations' 'attestations: read'
check_workflow 'attaches the verified directory only' 'release/pam-desktop-\*\.tar\.gz'
check_workflow 'a tag push always attaches' "if: github.event_name != 'workflow_dispatch' \\|\\| inputs.publish$"
if printf '%s\n' "$publish" | grep -Eq 'merge-multiple|pattern:|dist/'; then
    echo 'FAIL release.yml: publish merges artifacts, downloads by pattern or attaches from dist/'; failures=$((failures + 1))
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
