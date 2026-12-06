#!/usr/bin/env python3
"""What one host's main thread does over time at startup, from perf
(bench diagnostics, Linux):

    perf script -F comm,pid,tid,time,period,ip,sym,dso -i perf.data | \\
        python3 scripts/bench/perf_slices.py <first frame ms> <content ms> [slice ms]

The samples (perf record -g -e cpu-clock) of the main thread (tid == pid)
of the process named pam-desktop, from its first sample, go into slices of
<slice ms> (default 25). Each sample gets the most telling of its frames
(shader compiling, GSK render, snapshot, GTK layout, accessibility, CSS,
text, the core, image decoding; else its library); per slice: the main
thread's ms on CPU and the largest of those. Marks the probe's first frame
(window on screen) and content (script passed) times."""
import re
import sys
from collections import defaultdict

KINDS = (
    ("shaders", lambda sym, dso: "libLLVM" in dso or "libgallium" in dso and "compile" in sym),
    ("render", lambda sym, dso: sym.startswith("gsk_renderer_render") or sym.startswith("gsk_gl_renderer")
        or sym.startswith("gsk_ngl")),
    ("snapshot", lambda sym, dso: sym.startswith("gtk_widget_snapshot") or sym.startswith("gtk_snapshot")),
    ("gl", lambda sym, dso: "libgallium" in dso or "libGL" in dso or "libEGL" in dso),
    ("layout", lambda sym, dso: sym.startswith(("gtk_widget_measure", "gtk_widget_size_allocate", "gtk_widget_allocate"))),
    ("a11y", lambda sym, dso: "atspi" in sym or "at_context" in sym or sym.startswith("g_dbus")),
    ("css", lambda sym, dso: sym.startswith("gtk_css")),
    ("text", lambda sym, dso: any(n in dso for n in ("libpango", "libfontconfig", "libharfbuzz", "libfreetype"))),
    ("core", lambda sym, dso: sym.startswith(("pam_desktop_", "pd_", "pam_layout"))),
    ("decode", lambda sym, dso: any(n in dso for n in ("libjpeg", "libpng", "libwebp"))),
)
HEADER = re.compile(r"^(\S.*?)\s+(\d+)/(\d+)\s+([0-9.]+):\s+(\d+)")
FRAME = re.compile(r"^\s+[0-9a-f]+\s+(.*?)\s+\((.*)\)\s*$")


def kind_of(frames):
    for name, test in KINDS:
        if any(test(sym, dso) for sym, dso in frames):
            return name
    return frames[0][1].rsplit("/", 1)[-1] if frames else "?"


def main():
    first_frame, content = float(sys.argv[1]), float(sys.argv[2])
    size = float(sys.argv[3]) if len(sys.argv) > 3 else 25.0
    start = None
    slices = defaultdict(lambda: defaultdict(float))
    head, frames = None, []

    def flush():
        nonlocal start
        if not head:
            return
        comm, pid, tid, when, period = head
        if comm != "pam-desktop":
            return
        if start is None:
            start = when
        if pid != tid:
            return
        slices[int((when - start) * 1000 // size)][kind_of(frames)] += period / 1e6

    for line in sys.stdin:
        line = line.rstrip("\n")
        match = HEADER.match(line)
        if match:
            flush()
            head = (match.group(1), match.group(2), match.group(3), float(match.group(4)), int(match.group(5)))
            frames = []
            continue
        match = FRAME.match(line)
        if match and head:
            frames.append((re.sub(r"\+0x[0-9a-f]+$", "", match.group(1)), match.group(2)))
    flush()
    for index in range(max(slices) + 1 if slices else 0):
        at = index * size
        kinds = slices.get(index, {})
        marks = "".join(" <first frame" for _ in [0] if at <= first_frame < at + size) + \
            "".join(" <content" for _ in [0] if at <= content < at + size)
        top = ", ".join("%s %.1f" % item for item in sorted(kinds.items(), key=lambda item: -item[1])[:4])
        print("    %5.0f ms  main %4.1f  %s%s" % (at, sum(kinds.values()), top, marks))


if __name__ == "__main__":
    main()
