#!/usr/bin/env python3
"""Compares the C driver's and the Rust recorder's outputs case by case.

Usage: python3 compare.py <c output> <rust output>
Prints passed/total and the first divergent case (exit 1 when any differ)."""
import sys


def blocks(path):
    out, name, body = [], None, []
    for line in open(path, encoding="utf-8", errors="surrogateescape"):
        line = line.rstrip("\n")
        if line.startswith("case "):
            name, body = line[5:], []
        elif line == "end":
            out.append((name, body))
        else:
            body.append(line)
    return out


c, rust = blocks(sys.argv[1]), blocks(sys.argv[2])
passed = sum(1 for a, b in zip(c, rust) if a == b)
total = max(len(c), len(rust))
print("parity: %d/%d cases identical" % (passed, total))
for a, b in zip(c, rust):
    if a != b:
        print("first divergence: case %s" % a[0])
        for i, (x, y) in enumerate(zip(a[1], b[1])):
            if x != y:
                print("  line %d\n    C:    %s\n    Rust: %s" % (i + 1, x, y))
                break
        else:
            print("  output lengths differ: C %d lines, Rust %d lines" % (len(a[1]), len(b[1])))
        break
sys.exit(0 if passed == total and len(c) == len(rust) else 1)
