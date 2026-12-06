#!/usr/bin/env python3
"""Objective-C messages per selector, C minus Rust (bench diagnostics):

    python3 scripts/bench/objc_diff.py c1.txt,c2.txt rust1.txt,rust2.txt [count]

Each file is scripts/bench/objc_count.sh's output for one run; per side the
counts are averaged over the runs."""
import sys
from collections import defaultdict


def side(paths):
    runs = [p for p in paths.split(",") if p]
    counts = defaultdict(float)
    for path in runs:
        with open(path, errors="replace") as f:
            for line in f:
                number, _, selector = line.strip().partition(" ")
                if number.isdigit():
                    counts[selector] += int(number) / len(runs)
    return counts


def main():
    top = int(sys.argv[3]) if len(sys.argv) > 3 else 40
    c, r = side(sys.argv[1]), side(sys.argv[2])
    print("  messages per run, C / Rust: %.0f / %.0f" % (sum(c.values()), sum(r.values())))
    for name in sorted(set(c) | set(r), key=lambda n: -abs(c.get(n, 0) - r.get(n, 0)))[:top]:
        print("    %+8.0f  %8.0f / %8.0f  %s" % (c.get(name, 0) - r.get(name, 0), c.get(name, 0), r.get(name, 0), name[:100]))


if __name__ == "__main__":
    main()
