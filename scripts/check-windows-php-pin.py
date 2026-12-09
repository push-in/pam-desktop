#!/usr/bin/env python3
"""Fails when windows.php.net lists a PHP 8.5 build newer than the one PAM
Desktop pins for Windows (host/src/windows_php.c), or a different SHA-256 for
the pinned archive, naming the version, the archive and its SHA-256 to pin.

    scripts/check-windows-php-pin.py [--releases FILE_OR_URL] [--source windows_php.c]

It reads releases.json as the host does: the branch's version and its newest
non thread safe x64 build (nts-vsNN-x64, the newest compiler first).
"""

import argparse
import json
import os
import re
import sys
import urllib.request

RELEASES = "https://windows.php.net/downloads/releases/releases.json"
BRANCH = "8.5"
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PINNED = re.compile(
    r'const pam_php_pinned pam_php_pinned_archives\[\] = \{\s*\{"([^"]+)", "([^"]+)",\s*"([0-9a-f]{64})"\}'
)


def version_key(version):
    # The host's version_order: parts split on '.' and '-', a part that is not a number counts as 0.
    return [int(part) if part.isdigit() and len(part) <= 10 else 0 for part in re.split(r"[.-]", version)]


def newest_pin(source):
    with open(source, encoding="utf-8") as file:
        match = PINNED.search(file.read())
    if not match:
        sys.exit(f"{source}: no pinned PHP archive found")
    return match.groups()


def listed_build(text):
    entry = json.loads(text).get(BRANCH)
    if not isinstance(entry, dict) or not isinstance(entry.get("version"), str):
        sys.exit(f"releases.json lists no PHP {BRANCH} release")
    builds = sorted(
        (key for key, value in entry.items()
         if key.startswith("nts-vs") and key.endswith("-x64") and isinstance(value, dict) and "zip" in value),
        reverse=True,
    )
    if not builds:
        sys.exit(f"releases.json lists no non thread safe x64 build of PHP {entry['version']}")
    archive = entry[builds[0]]["zip"]
    return entry["version"], archive.get("path"), str(archive.get("sha256", "")).lower()


def read(location):
    if re.match(r"https?://", location):
        request = urllib.request.Request(location, headers={"User-Agent": "pam-desktop-pin-check"})
        with urllib.request.urlopen(request, timeout=60) as response:
            return response.read().decode("utf-8")
    with open(location, encoding="utf-8") as file:
        return file.read()


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--releases", default=RELEASES, help="releases.json, a file or a URL")
    parser.add_argument("--source", default=os.path.join(ROOT, "host", "src", "windows_php.c"))
    arguments = parser.parse_args()

    pinned_version, pinned_file, pinned_sha256 = newest_pin(arguments.source)
    version, file, sha256 = listed_build(read(arguments.releases))
    print(f"pinned: PHP {pinned_version} ({pinned_file}, sha256 {pinned_sha256})")
    print(f"listed: PHP {version} ({file}, sha256 {sha256})")
    if file == pinned_file and sha256 != pinned_sha256:
        print(f"::error::windows.php.net lists SHA-256 {sha256} for {file}, but the host pins {pinned_sha256}")
        return 1
    if version_key(version) > version_key(pinned_version):
        print(
            f"::error::windows.php.net lists PHP {version}, newer than the pinned {pinned_version}: pin "
            f'{{"{version}", "{file}", "{sha256}"}} first in pam_php_pinned_archives (host/src/windows_php.c), '
            "after checking that digest against the downloaded archive"
        )
        return 1
    print(f"PHP {pinned_version} is the newest {BRANCH} build windows.php.net lists")
    return 0


if __name__ == "__main__":
    sys.exit(main())
