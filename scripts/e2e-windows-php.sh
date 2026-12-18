#!/usr/bin/env bash
# Windows only (Git Bash): on a machine without PHP, the host installs the
# pinned official PHP and the application runs on it; a PHP it installed
# before that is older than the pin (PAM Desktop 2.4.2 to 2.4.6 installed
# 8.5.13)
# is replaced the same way; a current one is used as it is.
#
#   PAM_DESKTOP_HOST=build/pam-desktop.exe scripts/e2e-windows-php.sh [example]
#
# Run scripts/e2e-setup.sh first. The host gets an empty LOCALAPPDATA of its
# own, a PATH without PHP and PAM_DESKTOP_AUTO_INSTALL=1 (the consent).
set -uo pipefail

root=$(cd "$(dirname "$0")/.." && pwd)
apps=${PAM_E2E_DIR:-${RUNNER_TEMP:-/tmp}/pam-e2e}
example=${1:-trello}
host=${PAM_DESKTOP_HOST:-$root/build/pam-desktop.exe}
pinned=$(sed -n 's/^    {"\(8\.5\.[0-9.-]*\)", "php-.*-nts-Win32-vs[0-9]*-x64\.zip",$/\1/p' "$root/host/src/windows_php.c" | head -n 1)
if [ -z "$pinned" ]; then
    echo "no pinned PHP in host/src/windows_php.c"
    exit 1
fi
local_app_data=${RUNNER_TEMP:-/tmp}/pam-windows-php
runtimes="$local_app_data/PAM Desktop/php"
rm -rf "$local_app_data"
mkdir -p "$local_app_data"
no_php_path=$(printf '%s' "$PATH" | tr ':' '\n' | grep -vi 'php' | paste -sd: -)
if PATH=$no_php_path command -v php.exe >/dev/null 2>&1; then
    echo "a php.exe is still on PATH: $(PATH=$no_php_path command -v php.exe)"
    exit 1
fi

# `timeout` can be Windows' own sleep command: the run is killed after $1 seconds.
limited() {
    local seconds=$1
    shift
    "$@" &
    local pid=$!
    ( sleep "$seconds" && kill "$pid" 2>/dev/null ) &
    local watchdog=$!
    disown "$watchdog" 2>/dev/null
    wait "$pid"
    local status=$?
    kill "$watchdog" 2>/dev/null
    return $status
}

# run NAME: the example's end-to-end script on the host, its output in $log.
log=
run() {
    local state
    state=$(mktemp -d)
    log=$(mktemp)
    PATH=$no_php_path LOCALAPPDATA=$(cygpath -w "$local_app_data") PAM_DESKTOP_AUTO_INSTALL=1 \
        PAM_DESKTOP_SCRIPT=$(cygpath -w "$apps/$example/tests/e2e.json") \
        PAM_DESKTOP_STATE_DIR=$(cygpath -w "$state") PAM_DESKTOP_DATA_DIR=$(cygpath -w "$state/data") \
        PAM_DESKTOP_CACHE_DIR=$(cygpath -w "$state/cache") PAM_DESKTOP_WINDOW=1400x860 \
        limited 600 "$host" run "$(cygpath -w "$apps/$example")" >"$log" 2>&1
    local status=$?
    rm -rf "$state"
    echo "== $1 (exit $status)"
    grep '^pam-desktop' "$log"
    if [ $status -ne 0 ] || ! grep -q "pam-desktop script: passed" "$log"; then
        tail -20 "$log"
        echo "FAILED: $1"
        exit 1
    fi
}
expect() {
    if ! grep -qF "$1" "$log"; then
        echo "FAILED: the host did not say: $1"
        exit 1
    fi
}
refuse() {
    if grep -qF "$1" "$log"; then
        echo "FAILED: the host said: $1"
        exit 1
    fi
}

run "a machine without PHP"
expect "installed PHP $pinned at"
php="$runtimes/$pinned/php.exe"
version=$("$php" -r 'echo PHP_VERSION;')
echo "php -v: $("$php" -v | head -n 1)"
if [ "$version" != "${pinned%%-*}" ]; then
    echo "FAILED: the installed PHP is $version, not $pinned"
    exit 1
fi
modules=$("$php" -m | tr -d '\r')
for extension in curl exif fileinfo gd intl mbstring openssl pdo_sqlite sodium sqlite3 zip; do
    if ! grep -qx "$extension" <<<"$modules"; then
        echo "FAILED: the installed PHP does not load $extension"
        exit 1
    fi
done
echo "default extensions: loaded"

mv "$runtimes/$pinned" "$runtimes/8.5.13"
run "a PHP installed by PAM Desktop 2.4.6 (8.5.13)"
expect "PHP 8.5.13"
expect "is older than PHP $pinned"
expect "installed PHP $pinned at"

run "the pinned PHP already installed"
refuse "downloading PHP"
refuse "is older than"
echo "e2e windows php: passed (PHP $pinned)"
