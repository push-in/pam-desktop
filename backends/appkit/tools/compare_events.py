#!/usr/bin/env python3
# Copied from backends/win32/tools/compare_events.py (stage 9, norust/s9-win32).
"""Compares two `< event` logs of trace_replay (C vs Rust): monotonic times
(pointer time_ms, frame time_ms) are masked, and each run of consecutive
image-loaded/image-failed lines is sorted (two decoder threads finish in
any order, in both backends). Prints the first divergence."""
import re
import sys

POINTER = re.compile(r"^(< event pointer \{.*) \d+\}$")
FRAME = re.compile(r"^< event frame \d+$")


def normalize(line):
    line = line.rstrip("\n")
    line = POINTER.sub(r"\1 T}", line)
    if FRAME.match(line):
        return "< event frame T"
    return line


IMAGE = ("< event image-loaded ", "< event image-failed ")


def load(path):
    with open(path, encoding="utf-8") as f:
        lines = [normalize(line) for line in f if line.strip()]
    out, run = [], []
    for line in lines + [None]:
        if line is not None and line.startswith(IMAGE):
            run.append(line)
            continue
        out.extend(sorted(run))
        run = []
        if line is not None:
            out.append(line)
    return out


def main():
    a, b = load(sys.argv[1]), load(sys.argv[2])
    same = 0
    for x, y in zip(a, b):
        if x != y:
            break
        same += 1
    total = max(len(a), len(b))
    print(f"{same}/{total} lines equal (C {len(a)}, Rust {len(b)})")
    if same < total:
        print(f"first divergence at line {same + 1}:")
        print("  C:    " + (a[same] if same < len(a) else "<end>"))
        print("  Rust: " + (b[same] if same < len(b) else "<end>"))
        return 1
    return 0


sys.exit(main())
