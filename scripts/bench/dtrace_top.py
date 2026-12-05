#!/usr/bin/env python3
"""The main thread's CPU of two hosts, function by function, from DTrace
(bench diagnostics, macOS):

    python3 scripts/bench/dtrace_top.py c1.txt,c2.txt rust1.txt,rust2.txt [count] [hz]

Each file is the printed aggregation `@[ustack(100)] = count()` of a
`profile-<hz>` probe on the pam-desktop process (on-CPU samples only). The
main thread's stacks are the ones that run from the host's `main`. Per side
the samples are summed per function (inclusive: once per stack; self: the
innermost frame), turned into ms (1000 / hz per sample) and divided by the
runs. Printed: the main thread's ms per run, then the functions whose
inclusive and self ms differ the most, C minus Rust."""
import re
import sys
from collections import defaultdict

OFFSET = re.compile(r"\+0x[0-9a-f]+$")
MAIN = re.compile(r"`main$")


def frame(line):
    name = OFFSET.sub("", line.strip())
    if re.fullmatch(r"0x[0-9a-f]+", name):
        return "???"
    return name


def stacks(path):
    block = []
    with open(path, errors="replace") as f:
        for line in f:
            text = line.strip()
            if not text:
                block = []
                continue
            if text.isdigit() and block:
                yield [frame(entry) for entry in block], int(text)
                block = []
            else:
                block.append(text)


def side(paths, per_sample):
    runs = [p for p in paths.split(",") if p]
    total = 0.0
    inclusive, self_ms = defaultdict(float), defaultdict(float)
    for path in runs:
        for stack, count in stacks(path):
            if not any(MAIN.search(name) for name in stack):
                continue
            ms = count * per_sample
            total += ms
            self_ms[stack[0]] += ms
            for name in set(stack):
                inclusive[name] += ms
    n = max(len(runs), 1)
    return total / n, {k: v / n for k, v in inclusive.items()}, {k: v / n for k, v in self_ms.items()}, n


def main():
    top = int(sys.argv[3]) if len(sys.argv) > 3 else 40
    per_sample = 1000.0 / (float(sys.argv[4]) if len(sys.argv) > 4 else 997.0)
    ct, ci, cs, cn = side(sys.argv[1], per_sample)
    rt, ri, rs, rn = side(sys.argv[2], per_sample)
    print("  main thread ms per run, C / Rust: %.1f / %.1f (%d / %d runs)" % (ct, rt, cn, rn))
    for title, c, r in (("inclusive", ci, ri), ("self", cs, rs)):
        print("  %s ms per run, C - Rust, C / Rust:" % title)
        names = sorted(set(c) | set(r), key=lambda n: -abs(c.get(n, 0) - r.get(n, 0)))
        for name in names[:top]:
            print("    %+7.1f  %7.1f / %7.1f  %s" % (c.get(name, 0) - r.get(name, 0), c.get(name, 0), r.get(name, 0), name[:120]))


if __name__ == "__main__":
    main()
