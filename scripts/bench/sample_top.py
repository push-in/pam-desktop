#!/usr/bin/env python3
"""The busiest frames of a macOS `sample` report (bench diagnostics).

    python3 scripts/bench/sample_top.py sample.txt [count] [frame...]
    python3 scripts/bench/sample_top.py --diff c1.txt,c2.txt rust1.txt,rust2.txt [count]

Reads the call graph of each thread and counts, per frame, the samples in
which the thread was running under it (samples whose innermost frame is a
wait, such as mach_msg in the run loop, are left out). A frame that calls
itself counts once per stack. The system frameworks' frames are named in
both hosts, so the C and Rust reports can be set side by side even where the
Rust binary has no symbols. With frames named (a prefix of the frame's
name each), the busy samples under the first of them found on the main
thread are broken down instead: its callees one level down, then the frames
below it overall. With --diff, the main thread's busy samples per frame are
summed over the runs of each side, and the frames whose sums differ the
most are printed (C minus Rust): the system frames are named alike in both
hosts, so this shows which AppKit or Core Animation work one does more of."""
import re
import sys
from collections import defaultdict

LINE = re.compile(r"^(?P<indent>[ +!:|]*)(?P<count>\d+) (?P<name>.+?)(?:  \(in (?P<image>[^)]+)\))?"
                  r"(?: \+ \d+)?(?:  \[[^\]]*\])?\s*$")
THREAD = re.compile(r"^ {4}(?P<count>\d+) Thread_\d+(?P<label>.*)$")
WAITS = ("mach_msg", "__workq_kernreturn", "semaphore_wait", "semaphore_timedwait", "__psynch_cvwait",
         "__psynch_mutexwait", "kevent", "__select", "__semwait_signal", "__ulock_wait", "__sigsuspend",
         "nanosleep", "__wait4", "poll", "read", "__read_nocancel", "start_wqthread", "_pthread_wqthread")


class Node:
    __slots__ = ("name", "count", "children")

    def __init__(self, name, count):
        self.name, self.count, self.children = name, count, []


def busy_of(node, totals, outer):
    inner = sum(child.count for child in node.children)
    own = max(node.count - inner, 0)
    first = node.name.split(" ")[0]
    waiting = first in WAITS or first.startswith(("mach_msg", "semaphore_", "__psynch", "__ulock", "kevent"))
    busy = 0 if waiting else own
    for child in node.children:
        busy += busy_of(child, totals, outer | {node.name})
    if node.name not in outer:
        totals[node.name] += busy
    return busy


def find(node, prefix):
    """The busiest node whose name starts with `prefix`."""
    best, stack = None, [node]
    while stack:
        current = stack.pop()
        if current.name.startswith(prefix) and (best is None or current.count > best.count):
            best = current
        stack.extend(current.children)
    return best


def main_totals(path):
    """Busy samples per frame on the main thread of one report."""
    threads = parse(path)
    if not threads:
        return 0, {}
    main = max(threads, key=lambda r: r.count)
    totals = defaultdict(int)
    busy = sum(busy_of(child, totals, set()) for child in main.children)
    return busy, totals


def diff():
    top = int(sys.argv[4]) if len(sys.argv) > 4 else 40
    sides = []
    for paths in sys.argv[2:4]:
        busy, totals = 0, defaultdict(int)
        for path in paths.split(","):
            b, t = main_totals(path)
            busy += b
            for name, count in t.items():
                totals[name] += count
        sides.append((busy, totals))
    (cb, ct), (rb, rt) = sides
    print("  main thread busy samples, C / Rust: %d / %d" % (cb, rb))
    names = set(ct) | set(rt)
    ranked = sorted(names, key=lambda n: -abs(ct.get(n, 0) - rt.get(n, 0)))
    for name in ranked[:top]:
        print("    %+6d  %6d / %6d  %s" % (ct.get(name, 0) - rt.get(name, 0), ct.get(name, 0), rt.get(name, 0), name[:130]))


def parse(path):
    with open(path, errors="replace") as f:
        lines = f.read().split("\n")
    try:
        start = next(i for i, line in enumerate(lines) if line.startswith("Call graph:"))
    except StopIteration:
        return []
    threads = []
    stack = []  # (depth, node)
    for line in lines[start + 1:]:
        if not line.strip() or line.startswith("Total number in stack"):
            break
        thread = THREAD.match(line)
        if thread:
            root = Node("Thread" + thread.group("label"), int(thread.group("count")))
            threads.append(root)
            stack = [(-1, root)]
            continue
        match = LINE.match(line)
        if not match or not stack:
            continue
        depth = len(match.group("indent"))
        name = match.group("name").strip()
        if name.startswith("???") and match.group("image"):
            name = "??? (%s)" % match.group("image")
        node = Node(name, int(match.group("count")))
        while stack[-1][0] >= depth:
            stack.pop()
        stack[-1][1].children.append(node)
        stack.append((depth, node))
    return threads


def main():
    if sys.argv[1] == "--diff":
        return diff()
    path = sys.argv[1]
    top = int(sys.argv[2]) if len(sys.argv) > 2 else 40
    threads = parse(path)
    if not threads:
        print("  (no call graph)")
        return
    wanted = sys.argv[3:]
    if wanted:
        main = max(threads, key=lambda r: r.count) if threads else None
        for prefix in wanted:
            found = find(main, prefix) if main else None
            if not found:
                continue
            totals = defaultdict(int)
            busy = sum(busy_of(child, totals, set()) for child in found.children)
            direct = defaultdict(int)
            for child in found.children:
                direct[child.name] += busy_of(child, defaultdict(int), set())
            print("  under %s: %d busy samples; callees:" % (found.name[:100], busy))
            for frame, count in sorted(direct.items(), key=lambda item: -item[1])[:15]:
                print("    %6d  %s" % (count, frame[:150]))
            print("  all frames below:")
            for frame, count in sorted(totals.items(), key=lambda item: -item[1])[:top]:
                print("    %6d  %s" % (count, frame[:150]))
            return
        print("  none of %s on the main thread" % ", ".join(wanted))
        return
    ranked = []
    for root in threads:
        totals = defaultdict(int)
        busy = sum(busy_of(child, totals, set()) for child in root.children)
        ranked.append((busy, root.name, totals))
    for busy, name, totals in sorted(ranked, key=lambda r: -r[0])[:3]:
        print("  %s: %d busy samples" % (name[:80], busy))
        for frame, count in sorted(totals.items(), key=lambda item: -item[1])[:top]:
            print("    %6d  %s" % (count, frame[:150]))


if __name__ == "__main__":
    main()
