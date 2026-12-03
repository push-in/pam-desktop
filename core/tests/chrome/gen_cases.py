#!/usr/bin/env python3
"""Seeded cases for the stage 5h chrome parity check (core/tests/chrome).

Usage: python3 gen_cases.py <seed> <count> > cases.txt

Each case builds a scene with mutations (stage 5a's `m ...` lines), then runs
a random script over the toasts, marquees, error overlay, inspector and
observers: shows, dismissals, reports and overlay commands, pointer moves,
rebuilds, clock steps with animator ticks and due timers, and scene flushes
to the recording backend. recorder/ (Rust) and driver.c (C) print the same
lines for it."""
import json
import os
import random
import re
import struct
import sys

seed, count = int(sys.argv[1]), int(sys.argv[2])
rng = random.Random(seed)

HERE = os.path.dirname(os.path.abspath(__file__))
KEYS = {}
with open(os.path.join(HERE, "..", "..", "include", "pd_keys.h"), encoding="utf-8") as header:
    for name, value in re.findall(r"PD_KEY_([A-Z0-9_]+) = (\d+)", header.read()):
        KEYS[name] = int(value)
K = KEYS


def f32(value):
    return "x%08x" % struct.unpack(">I", struct.pack(">f", value))[0]


def f64v(value):
    return "F:%016x" % struct.unpack(">Q", struct.pack(">d", value))[0]


def sv(text):
    return "S:" + text.encode("utf-8").hex()


def hexs(text, tag="S:"):
    data = text.encode("utf-8") if isinstance(text, str) else text
    return tag + data.hex()


# ---- WireMap encoding (as core/tests/modules/gen_cases.py) ----------------------

def enc_value(value):
    kind, v = value
    if kind == "t":
        b = v.encode("utf-8")
        return b"\x01" + struct.pack("<I", len(b)) + b
    if kind == "i":
        return b"\x02" + struct.pack("<q", v)
    if kind == "f":
        return b"\x03" + struct.pack("<d", v)
    if kind == "b":
        return b"\x04" + bytes([v])
    raise ValueError(kind)


def wiremap(entries):
    items = sorted(entries.items(), key=lambda kv: kv[0].encode())
    out = struct.pack("<H", len(items))
    for key, value in items:
        k = key.encode()
        out += struct.pack("<H", len(k)) + k + enc_value(value)
    return out


WORDS = ["Saved", "Olá", "erro", "café", "Network unavailable", "x", "", "Tap to retry",
         "日本語のテキスト", "emoji \U0001F600 ok", "line\nbreak", "a b c d e f g h i j k l m n o p",
         "A much longer message that certainly needs to wrap over several lines of the toast"]


def text():
    return rng.choice(WORDS) if rng.random() < 0.8 else " ".join(rng.choice(WORDS) for _ in range(rng.randint(1, 6)))


# ---- scene ------------------------------------------------------------------------

KINDS = [11, 4, 2, 3, 5, 7, 8]


class Scene:
    def __init__(self, out, width, height):
        self.out = out
        self.parent = {1: 0}
        self.kind = {1: 1}
        self.next = 2
        self.width, self.height = width, height

    def apply(self, lines):
        if not lines:
            return
        self.out.append("apply %d" % len(lines))
        self.out.extend(lines)

    def props(self, kind):
        props = []
        r = rng.random()
        if kind in (4, 5):
            props.append((K["TEXT"], sv(text() if rng.random() < 0.6 else "Sliding marquee text " * rng.randint(1, 5))))
            if rng.random() < 0.5:
                props.append((K["TEXT_ELLIPSIZE_MODE"], "I:%d" % rng.choice([5, 5, 5, 1, 4])))
            if rng.random() < 0.6:
                props.append((K["NUMBER_OF_LINES"], "I:%d" % rng.choice([1, 1, 1, 0, 2])))
            if rng.random() < 0.5:
                props.append((K["FONT_SIZE"], f64v(rng.choice([10.0, 12.0, 14.0, 17.5, 22.0]))))
            if rng.random() < 0.3:
                props.append((K["FONT_WEIGHT"], "I:%d" % rng.choice([400, 600, 700])))
            if rng.random() < 0.3:
                props.append((K["TEXT_COLOR"], "I:%d" % rng.choice([0xFF000000, 0xFF336699, -1])))
            if rng.random() < 0.2:
                props.append((K["LETTER_SPACING"], f64v(rng.choice([0.5, 1.0]))))
        if rng.random() < 0.4:
            props.append((K["PADDING"], f64v(rng.choice([0.0, 4.0, 8.5, 12.0]))))
        if rng.random() < 0.2:
            props.append((K["PADDING_LEFT"], f64v(rng.choice([2.0, 6.0]))))
        if rng.random() < 0.2:
            props.append((K["BORDER_WIDTH"], f64v(rng.choice([1.0, 2.0]))))
        if rng.random() < 0.4:
            props.append((K["BACKGROUND_COLOR"], "I:%d" % rng.choice([0xFFFFFFFF, 0x80FF0000, 0])))
        if rng.random() < 0.2:
            props.append((K["BORDER_RADIUS"], f64v(rng.choice([4.0, 8.333333]))))
        if rng.random() < 0.2:
            props.append((K["OPACITY"], f64v(rng.choice([0.5, 1.0, 0.333333]))))
        if rng.random() < 0.3:
            props.append((K["TEST_ID"], sv(rng.choice(["card", "row-1", "título", "x" * 20]))))
        if rng.random() < 0.2:
            props.append((K["NATIVE_STATE_STYLES"], sv(rng.choice(
                ['{"3":{},"g":1}', '{"1":{"10":2},"2":{}}', '{"11":{},"12":{},"99":{}}', "not json", "[]"]))))
        if rng.random() < 0.2:
            props.append((K["ACCESSIBILITY_LABEL"], sv(text())))
        for handler in ("ON_PRESS", "ON_INTERSECT", "ON_RESIZE", "ON_MUTATE"):
            if rng.random() < 0.25:
                props.append((K[handler], "B:1"))
        if rng.random() < 0.1:
            props.append((K["POINTER_EVENTS"], "I:%d" % rng.choice([1, 2, 3])))
        seen = {}
        for key, value in props:
            seen[key] = value
        return " ".join("%d %s" % kv for kv in seen.items()), len(seen)

    def layout(self, node):
        w = rng.choice([0.0, 20.0, 60.0, 120.5, 200.0, 320.0])
        h = rng.choice([0.0, 18.0, 24.0, 40.0, 100.0])
        x = rng.choice([0.0, 10.0, 33.5, 300.0, self.width - 10, self.width + 50, -80.0])
        y = rng.choice([0.0, 12.0, 50.0, 250.0, self.height - 5, self.height + 40])
        return "m layout %d %s %s %s %s" % (node, f32(x), f32(y), f32(w), f32(h))

    def build(self):
        lines = ["m create 1 0 0 1 0", "m root 1",
                 "m layout 1 %s %s %s %s" % (f32(0.0), f32(0.0), f32(self.width), f32(self.height))]
        for _ in range(rng.randint(1, 9)):
            lines.extend(self.create())
        if rng.random() < 0.6:
            lines.extend(self.marquee())
        self.apply(lines)

    def marquee(self):
        """A line that does not fit its box, on screen: it slides."""
        node = self.next
        self.next += 1
        index = len([c for c, p in self.parent.items() if p == 1])
        self.parent[node] = 1
        self.kind[node] = 4
        props = [(K["TEXT"], sv("Breaking news: " + text() + " and the line keeps going on")),
                 (K["TEXT_ELLIPSIZE_MODE"], "I:5"), (K["NUMBER_OF_LINES"], "I:1")]
        if rng.random() < 0.5:
            props.append((K["PADDING"], f64v(rng.choice([2.0, 6.5]))))
        if rng.random() < 0.3:
            props.append((K["BORDER_WIDTH"], f64v(1.0)))
        if rng.random() < 0.3:
            props.append((K["FONT_SIZE"], f64v(rng.choice([11.0, 15.0]))))
        body = " ".join("%d %s" % kv for kv in props)
        x, y = rng.choice([4.0, 20.0, 33.25]), rng.choice([8.0, 40.0, 120.5])
        w, h = rng.choice([60.0, 101.5, 150.0, 400.0]), rng.choice([20.0, 24.0, 30.0])
        return ["m create %d 1 %d 4 %d %s" % (node, index, len(props), body),
                "m layout %d %s %s %s %s" % (node, f32(x), f32(y), f32(w), f32(h))]

    def create(self):
        node = self.next
        self.next += 1
        parent = rng.choice([p for p in self.parent if self.kind.get(p) not in (4, 5, 7)] or [1])
        kind = rng.choice(KINDS)
        props, n = self.props(kind)
        index = len([c for c, p in self.parent.items() if p == parent])
        self.parent[node] = parent
        self.kind[node] = kind
        return ["m create %d %d %d %d %d %s" % (node, parent, index, kind, n, props), self.layout(node)]

    def subtree(self, node):
        out = [node]
        for child, parent in list(self.parent.items()):
            if parent == node:
                out.extend(self.subtree(child))
        return out

    def mutate(self):
        nodes = [n for n in self.parent if n != 1]
        r = rng.random()
        if not nodes or r < 0.3:
            self.apply(self.create())
            return
        node = rng.choice(nodes)
        if r < 0.55:
            self.apply([self.layout(node)])
        elif r < 0.75:
            key, value = rng.choice([
                (K["TEXT"], sv("Sliding marquee text " * rng.randint(1, 4))),
                (K["TEXT"], sv("ok")),
                (K["TEXT_ELLIPSIZE_MODE"], "I:5"),
                (K["TEXT_ELLIPSIZE_MODE"], "N"),
                (K["NUMBER_OF_LINES"], "I:1"),
                (K["ON_INTERSECT"], "B:1"),
                (K["ON_RESIZE"], "N"),
                (K["ON_MUTATE"], "B:1"),
                (K["PADDING"], f64v(3.0)),
                (K["TEST_ID"], sv("updated")),
            ])
            self.apply(["m update %d %d %s" % (node, key, value)])
        else:
            for gone in self.subtree(node):
                self.parent.pop(gone, None)
                self.kind.pop(gone, None)
            self.apply(["m remove %d" % node])


# ---- error reports ------------------------------------------------------------------

def report():
    r = rng.random()
    if r < 0.1:
        return rng.choice(["it crashed", "", "Segmentation fault ✗ " * 3, "x" * 300])
    if r < 0.15:
        return "PAMERR1\n" + rng.choice(["{not json", "[1,2]", "null", '"text"'])
    value = {"version": 2}
    if rng.random() < 0.9:
        value["type"] = rng.choice(["App\\Broken", "Pam\\Desktop\\TemplateException", "ParseError",
                                    "CompileError", "RuntimeException", "", "Deep\\Name\\Space\\Error"])
    if rng.random() < 0.9:
        value["message"] = text() if rng.random() < 0.8 else "Ü" * rng.randint(1, 80)
    if rng.random() < 0.8:
        value["file"] = rng.choice(["index.php", "src/Home.php", "", "/abs/path/ç.php"])
    if rng.random() < 0.8:
        value["line"] = rng.choice([0, 1, 12, 1500, -3, 12.5, "7"])
    if rng.random() < 0.85:
        value["phase"] = rng.choice(["boot", "render", "event", "module", "promise", "hot-reload", "native",
                                     "worker", "", "other"])
    if rng.random() < 0.8:
        value["fatal"] = rng.choice([True, False, False, "yes", 1])
    if rng.random() < 0.8:
        frames = []
        for _ in range(rng.choice([0, 1, 2, 3, 5, 8])):
            frame = {}
            if rng.random() < 0.8:
                frame["file"] = rng.choice(["vendor/x.php", "index.php", "src/A.php"])
            if rng.random() < 0.9:
                frame["line"] = rng.choice([3, 12, 0, 99, 2.5])
            if rng.random() < 0.9:
                frame["call"] = rng.choice(["X::run()", "Home->press()", "{closure}()", ""])
            if rng.random() < 0.9:
                frame["kind"] = rng.choice(["app", "framework", "framework", "internal"])
            frames.append(frame if rng.random() < 0.95 else 7)
        value["frames"] = frames if rng.random() < 0.95 else {"0": 1}
    if rng.random() < 0.6:
        value["appFrame"] = rng.choice([0, 1, 2, 9, -1, 1.0])
    if rng.random() < 0.5:
        snippet = {"file": "index.php"}
        if rng.random() < 0.9:
            snippet["start"] = rng.choice([1, 11, 98])
        if rng.random() < 0.9:
            snippet["line"] = rng.choice([1, 12, 100, 0])
        if rng.random() < 0.9:
            snippet["lines"] = [rng.choice(["a();", "b();", "", "  $x = 1;", 5]) for _ in range(rng.choice([0, 1, 3, 20]))]
        value["snippet"] = snippet if rng.random() < 0.9 else "no"
    if rng.random() < 0.6:
        value["fingerprint"] = rng.choice(["abc", "def", "", "worker-stopped"])
    return "PAMERR1\n" + json.dumps(value, ensure_ascii=rng.random() < 0.5)


def toast_request():
    entries = {}
    if rng.random() < 0.5:
        entries["title"] = ("t", text())
    if rng.random() < 0.9:
        entries["message"] = ("t", text())
    for key in ("bottom", "fitContent", "long"):
        if rng.random() < 0.3:
            entries[key] = ("b", rng.randint(0, 1))
    for key, choices in (("durationMs", [100, 1500, 4000, 90000]), ("titleLines", [0, 2, 9]),
                         ("titleColor", [0xFF112233]), ("messageColor", [0xFF445566]),
                         ("backgroundColor", [0xFFEEEEEE]), ("accentColor", [0xFF00FF00]),
                         ("borderColor", [0xFF000000]), ("iconColor", [0xFFAA0000])):
        if rng.random() < 0.25:
            entries[key] = ("i", rng.choice(choices))
    for key, choices in (("accentWidth", [0.0, 3.0, 50.0]), ("paddingHorizontal", [0.0, 20.0, 100.0]),
                         ("paddingVertical", [5.0, 80.0]), ("cornerRadius", [0.0, 12.5]),
                         ("elevation", [0.0, 0.5, 3.0, 30.0]), ("titleSize", [0.5, 16.0, 200.0]),
                         ("messageSize", [11.0]), ("iconSize", [24.0, 0.0, 100.0]),
                         ("minHeight", [0.0, 120.0, 500.0]), ("offset", [0.0, 60.0, 20000.0]),
                         ("borderWidth", [1.0, 20.0, -2.0])):
        if rng.random() < 0.25:
            entries[key] = ("f", rng.choice(choices))
    if rng.random() < 0.2:
        entries["accentWidth"] = ("i", 4)
    if rng.random() < 0.25:
        entries["iconGlyph"] = ("t", rng.choice(["★", "", "!"]))
    if rng.random() < 0.25:
        entries["iconSource"] = ("t", rng.choice(["https://x/y.png", ""]))
    if rng.random() < 0.15:
        entries["iconFontFamily"] = ("t", rng.choice(["Icons", ""]))
    if rng.random() < 0.15:
        entries["fontFamily"] = ("t", "Serif")
    return wiremap(entries)


LOCALES = ["en", "pt-BR", "es", "fr", ""]


def case(n):
    out = ["case %d" % n]
    width = rng.choice([800.0, 360.0, 120.0, 1280.0])
    height = rng.choice([600.0, 200.0, 900.0])
    if (width, height) != (800.0, 600.0):
        out.append("viewport %s %s" % (f32(width), f32(height)))
    if rng.random() < 0.3:
        out.append("dev 0")
    if rng.random() < 0.3:
        out.append("locale %s" % hexs(rng.choice(LOCALES)))
    scene = Scene(out, width, height)
    scene.build()
    now = 1000
    for _ in range(rng.randint(4, 30)):
        r = rng.random()
        if r < 0.15:
            scene.mutate()
        elif r < 0.22:
            out.append("evaluate")
        elif r < 0.32:
            now += rng.choice([0, 16, 100, 250, 700, 1200, 1300, 2100, 5000])
            out.append("now %d" % now)
            out.append("timers")
            out.append("tick")
        elif r < 0.38:
            out.append("toast %s" % hexs(toast_request(), "Y:"))
        elif r < 0.41:
            out.append(rng.choice(["tdismiss", "tremove"]))
        elif r < 0.50:
            out.append("report %s" % hexs(report()))
        elif r < 0.56:
            out.append("run %d" % rng.randint(0, 10))
        elif r < 0.58:
            out.append(rng.choice(["escape", "stopped", "committed", "oreset"]))
        elif r < 0.64:
            out.append("orebuild %d" % rng.randint(0, 1))
        elif r < 0.67:
            out.append("otoggle")
        elif r < 0.73:
            out.append("ipointer %d %d %s %s" % (rng.choice([0, 0, 2, 2, 2, 1, 3]), rng.choice([0, 0, 1]),
                                                f32(rng.uniform(-10, width + 10)), f32(rng.uniform(-10, height + 10))))
        elif r < 0.77:
            out.append("irebuild")
        elif r < 0.80:
            nodes = list(scene.parent) + [999]
            out.append("describe %d" % rng.choice(nodes))
        elif r < 0.82:
            out.append("invalidate")
        elif r < 0.84:
            if rng.random() < 0.3:
                out.append("reduced %d" % rng.randint(0, 1))
            else:
                # A run of frames: rests end, tweens advance and finish.
                out.append("evaluate")
                for _ in range(rng.randint(2, 12)):
                    now += rng.choice([16, 33, 250, 1200, 1250, 3000])
                    out.extend(["now %d" % now, "timers", "tick"])
                    if rng.random() < 0.2:
                        out.append("flush")
        elif r < 0.92:
            out.append("flush")
        else:
            out.append("state")
    out.extend(["evaluate", "flush", "state", "end"])
    return out


lines = []
for n in range(count):
    lines.extend(case(n))
sys.stdout.write("\n".join(lines) + "\n")
