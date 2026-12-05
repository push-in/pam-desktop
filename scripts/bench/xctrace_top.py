#!/usr/bin/env python3
"""The main thread's CPU of two hosts, frame by frame, from Instruments'
Time Profiler (bench diagnostics, macOS):

    python3 scripts/bench/xctrace_top.py c1.xml,c2.xml rust1.xml,rust2.xml [count]

Each file is `xctrace export --xpath '/trace-toc/run[@number="1"]/data/
table[@schema="time-profile"]'` of one `xctrace record --template 'Time
Profiler' --launch` run of a host. Per side, the main thread's samples of
the pam-desktop process are summed per frame (inclusive: once per stack;
self: the innermost frame) and divided by the runs. Printed: the main
thread's ms per run, then the frames whose inclusive and self ms differ the
most, C minus Rust. The system frames are named alike in both hosts, so
this shows which AppKit, Core Animation, Core Text or libsystem work one
host does more of; the hosts' own frames are listed under their names."""
import sys
import xml.etree.ElementTree as ET
from collections import defaultdict


def frame_name(element, binaries):
    name = element.get("name")
    binary = element.find("binary")
    image = None
    if binary is not None:
        image = binary.get("name") or binaries.get(binary.get("ref"))
    if not name or name.startswith("0x"):
        name = "??? (%s)" % (image or "?")
    return name


def load(path):
    """Per frame: (inclusive ns, self ns) on the main thread, and its total."""
    ids = {}
    binaries = {}
    inclusive = defaultdict(int)
    self_ns = defaultdict(int)
    total = 0
    for _, element in ET.iterparse(path, events=("end",)):
        tag = element.tag
        ident = element.get("id")
        if tag == "binary" and ident:
            binaries[ident] = element.get("name")
        elif tag == "frame" and ident:
            ids[ident] = frame_name(element, binaries)
        elif tag == "backtrace" and ident:
            frames = []
            for child in element:
                if child.tag != "frame":
                    continue
                frames.append(ids.get(child.get("ref")) if child.get("ref") else ids.get(child.get("id")))
            ids[ident] = [f for f in frames if f]
        elif tag in ("thread", "weight", "thread-state") and ident:
            ids[ident] = element.get("fmt") or element.text or ""
            if tag == "weight":
                ids[ident] = element.text or "0"
        elif tag == "row":
            def value(name):
                child = element.find(name)
                if child is None:
                    return None
                return ids.get(child.get("ref")) if child.get("ref") else ids.get(child.get("id"))
            thread = value("thread") or ""
            if thread.startswith("Main Thread") and "pam-desktop" in thread:
                weight = int(float(value("weight") or 0))
                stack = value("backtrace") or []
                total += weight
                if stack:
                    self_ns[stack[0]] += weight
                for name in set(stack):
                    inclusive[name] += weight
            element.clear()
    return total, inclusive, self_ns


def side(paths):
    runs = [p for p in paths.split(",") if p]
    total, inclusive, self_ns = 0, defaultdict(float), defaultdict(float)
    for path in runs:
        t, i, s = load(path)
        total += t
        for name, ns in i.items():
            inclusive[name] += ns
        for name, ns in s.items():
            self_ns[name] += ns
    n = max(len(runs), 1)
    scale = 1e6 * n
    return total / scale, {k: v / scale for k, v in inclusive.items()}, {k: v / scale for k, v in self_ns.items()}, n


def main():
    top = int(sys.argv[3]) if len(sys.argv) > 3 else 40
    ct, ci, cs, cn = side(sys.argv[1])
    rt, ri, rs, rn = side(sys.argv[2])
    print("  main thread ms per run, C / Rust: %.1f / %.1f (%d / %d runs)" % (ct, rt, cn, rn))
    for title, c, r in (("inclusive", ci, ri), ("self", cs, rs)):
        print("  %s ms per run, C - Rust, C / Rust:" % title)
        names = sorted(set(c) | set(r), key=lambda n: -abs(c.get(n, 0) - r.get(n, 0)))
        for name in names[:top]:
            print("    %+7.1f  %7.1f / %7.1f  %s" % (c.get(name, 0) - r.get(name, 0), c.get(name, 0), r.get(name, 0), name[:120]))


if __name__ == "__main__":
    main()
