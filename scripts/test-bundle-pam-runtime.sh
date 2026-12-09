#!/usr/bin/env bash
# A desktop application built with a PAM runtime must open on a machine that
# has neither PAM nor PHP. This builds a new application of the `desktop`
# template against this working tree with the `pam` on PATH as its PHP, then
# starts the bundle's launcher with a clean environment (env -i, empty HOME,
# PATH=/usr/bin:/bin) and fails unless its window shows up and the
# application is still running a few seconds later.
#
#   xvfb-run -a scripts/test-bundle-pam-runtime.sh [work directory]
#
# PAM_DESKTOP_HOST points at the host binary to bundle (CI builds it from this
# tree); without it the package uses its released host. The launcher's log is
# left in <work directory>/run.log.
set -euo pipefail

root=$(cd "$(dirname "$0")/.." && pwd)
work=${1:-$(mktemp -d "${RUNNER_TEMP:-/tmp}/pam-desktop-bundle.XXXXXX")}
name=bundle-check
app="${work}/${name}"
output="${work}/out"
log="${work}/run.log"

if [ -z "${DISPLAY:-}" ]; then
    echo "test-bundle-pam-runtime: no DISPLAY; run it under xvfb-run" >&2
    exit 2
fi
command -v pam >/dev/null || { echo "test-bundle-pam-runtime: no pam on PATH" >&2; exit 2; }
command -v xdotool >/dev/null || { echo "test-bundle-pam-runtime: xdotool is missing" >&2; exit 2; }

mkdir -p "${work}"
rm -rf "${app}" "${output}"
echo "runtime: $(pam --version | head -1) ($(command -v pam))"

# A new application, with pushinbr/pam-desktop from this working tree. The
# copy (symlink: false) is what a released package looks like to the build.
(cd "${work}" && pam init "${name}" --template desktop --no-install >/dev/null)
pam composer config --working-dir="${app}" repositories.framework \
    "{\"type\": \"path\", \"url\": \"${root}\", \"options\": {\"symlink\": false, \"versions\": {\"pushinbr/pam-desktop\": \"2.99.0\"}}}"
pam composer update --working-dir="${app}" --no-interaction --no-progress --quiet
(cd "${app}" && pam desktop init >/dev/null)
(cd "${app}" && pam desktop build --output "${output}")

launcher=$(find "${output}" -path "*/bin/${name}" -type f -perm -u+x | head -1)
if [ -z "${launcher}" ]; then
    echo "test-bundle-pam-runtime: the build wrote no launcher bin/${name} under ${output}" >&2
    find "${output}" -maxdepth 3 >&2
    exit 1
fi
# shellcheck disable=SC2016 # PHP code, not shell
title=$(pam -r 'echo json_decode((string) file_get_contents($argv[1]), true)["name"] ?? "";' "${app}/pam-desktop.json" 2>/dev/null || true)
title=${title:-${name}}
echo "launcher: ${launcher}"
echo "window title: ${title}"

home="${work}/home"
rm -rf "${home}"
mkdir -p "${home}/run"
chmod 700 "${home}/run"
env -i HOME="${home}" PATH=/usr/bin:/bin DISPLAY="${DISPLAY}" XAUTHORITY="${XAUTHORITY:-}" \
    XDG_RUNTIME_DIR="${home}/run" LANG=C.UTF-8 \
    setsid "${launcher}" >"${log}" 2>&1 </dev/null &
pid=$!

stop() {
    kill -TERM -- "-${pid}" 2>/dev/null || true
    sleep 1
    kill -KILL -- "-${pid}" 2>/dev/null || true
}

window=""
for _ in $(seq 1 60); do
    window=$(xdotool search --name "^${title}\$" 2>/dev/null | head -1 || true)
    [ -n "${window}" ] && break
    kill -0 "${pid}" 2>/dev/null || break
    sleep 0.5
done

status=0
if [ -z "${window}" ]; then
    if kill -0 "${pid}" 2>/dev/null; then
        echo "test-bundle-pam-runtime: no window \"${title}\" after 30 s" >&2
    else
        wait "${pid}" && code=0 || code=$?
        echo "test-bundle-pam-runtime: the launcher exited with status ${code} before any window showed up" >&2
    fi
    status=1
else
    # The window alone is not enough: the PHP worker may fail right after it.
    sleep 5
    if ! kill -0 "${pid}" 2>/dev/null; then
        echo "test-bundle-pam-runtime: the application exited within 5 s of opening its window" >&2
        status=1
    elif grep -E 'PAM-E[0-9]{3}|Fatal error|Uncaught' "${log}" >&2; then
        echo "test-bundle-pam-runtime: the application logged the error above" >&2
        status=1
    fi
fi
stop
echo "--- launcher log (first 40 lines)"
head -40 "${log}" || true
if [ "${status}" -eq 0 ]; then
    echo "bundle opens on a clean machine: window ${window}, $(du -sh "$(dirname "$(dirname "${launcher}")")" | cut -f1)"
fi
exit "${status}"
