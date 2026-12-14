#!/usr/bin/env python3
"""Whether a change can move what the C vs Rust benchmark measures
(platforms.yml, job bench): reads changed paths, one per line, on stdin.

    git diff --no-renames --name-only "$BASE"...HEAD | python3 scripts/bench/needs_bench.py

(--no-renames: a rename lists its source too, so moving a measured file
out to docs/ still counts.)

Prints `true` (and the first paths that count) or `false`. The benchmark
runs the host built from the C sources (core, engine, pixels, host,
backends, include, the Makefile) on six applications: slack, spotify,
trello and vscode, and the terminal (an SSH shell through packages/ssh and
host/modules/ssh, against a local sshd) and counter examples, all on the
PHP framework of packages/*/src. Documentation, tests of the libraries and
the other examples do not change a measurement; a path this file does not
know counts, so a new directory is measured until it is listed here.
"""
import fnmatch
import sys

APPS = ("slack", "spotify", "trello", "vscode", "terminal", "counter")

# Never measured: matched first.
IGNORED = (
    "*.md",
    "docs/*",
    "LICENSE*",
    "NOTICE",
    ".gitattributes",
    ".gitignore",
    ".editorconfig",
    # tests of the C libraries and of the PHP packages (not the applications'
    # tests/e2e.json, which is the CPU script)
    "core/tests/*",
    "engine/tests/*",
    "pixels/tests/*",
    "host/tests/*",
    "host/modules/*/tests/*",
    "backends/*/tests/*",
    "packages/*/tests/*",
    "packages/*/phpunit.xml*",
    "packages/*/phpstan*",
    # Windows only: the benchmark runs on macOS and Linux
    "backends/win32/*",
    "host/windows/*",
    # workflows other than the benchmark's own
    ".github/*",
    # scripts other than the benchmark's and the applications' setup
    "scripts/*",
)

# Measured, even where IGNORED would match.
MEASURED = (
    ".github/workflows/platforms.yml",
    "scripts/bench/*",
    "scripts/e2e-setup.sh",
    # builds the tarball whose host the benchmark runs
    "scripts/package-host.sh",
)


def needs_bench(path):
    """True when a change to path can change a benchmark result."""
    if any(fnmatch.fnmatchcase(path, pattern) for pattern in MEASURED):
        return True
    if path.startswith("examples/"):
        return path.split("/")[1] in APPS
    return not any(fnmatch.fnmatchcase(path, pattern) for pattern in IGNORED)


def main():
    paths = [line.strip() for line in sys.stdin if line.strip()]
    measured = [path for path in paths if needs_bench(path)]
    print("true" if measured else "false")
    for path in measured[:10]:
        print(f"  {path}", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
