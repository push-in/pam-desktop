#!/bin/sh
# Builds the module with MinGW-w64 and runs test_ssh.exe (unit tests, no
# server) under Wine, in a throwaway container with no network (loopback
# only), removed by its exact id at the end.
#
#   wine.sh <build dir> [image]      image: default pam-win32-wine:local,
#                                    or one built from tests/Dockerfile.wine
set -eu
here=$(cd "$(dirname "$0")/.." && pwd)
build=$1
image=${2:-pam-win32-wine:local}
mkdir -p "$build/home"
id=$(docker run -d --network none --user "$(id -u):$(id -g)" -e HOME=/build/home -e WINEPREFIX=/build/home/wine \
    -v "$here:/src:ro" -v "$build:/build" "$image" sleep 3600)
trap 'docker rm -f "$id" >/dev/null' EXIT
docker exec "$id" sh -c 'cd /src && make -s -j4 CC=x86_64-w64-mingw32-gcc AR=x86_64-w64-mingw32-ar BUILD=/build /build/test_ssh.exe' 2>&1 \
    | grep -v 'LIBSSH2_LIBRARY\|libssh2_priv.h:53\|command-line\|In file included\|\^~' || true
docker exec "$id" sh -c 'wineboot -i >/dev/null 2>&1; cd /build && timeout 600 wine test_ssh.exe'
