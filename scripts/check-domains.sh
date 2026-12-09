#!/bin/sh
# Fails when a tracked file outside the changelogs names a domain the project
# does not own: whoever registers it would serve the schemas an editor fetches
# ($schema, $id), the links users copy and the identity GitHub gives commits
# made with its addresses (push-in/pam-team#396). Case-insensitive, like DNS,
# and subdomains included.
#
# core/tests/modules/gen_cases.py is left out on purpose: its cases are frozen
# by core/tests/modules/fixtures.sha256, recorded from the Rust modules
# recorder that no longer exists, so its strings cannot change without losing
# that oracle. They are inputs to URL checks and are never resolved.
set -eu
ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd -P)
status=0
git -C "$ROOT" grep -n -i -I -E '(^|[^a-z0-9-])pam\.dev($|[^a-z0-9-])' -- . \
    ':!CHANGELOG.md' ':!**/CHANGELOG.md' ':!core/tests/modules/gen_cases.py' || status=$?
case $status in
0) printf 'Tracked files name a domain the project does not own (above).\n' >&2; exit 1 ;;
1) printf 'No tracked file names an unowned domain.\n' ;;
*) printf 'git grep failed (%s)\n' "$status" >&2; exit 2 ;;
esac
