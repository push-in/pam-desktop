#!/usr/bin/env python3
"""Writes seeded stage 5d sessions (interaction, gestures, scrolling, motion,
animator) that the C driver and the Rust recorder both replay.

Usage: python3 gen_controllers.py <pd_keys.h> <seed> <count> > sessions.txt
"""
import random
import re
import struct
import sys

KEYS_HEADER, SEED, COUNT = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
rng = random.Random(SEED)

KEY = {}
for name, value in re.findall(r"X\((\w+), (\d+)\)", open(KEYS_HEADER, encoding="utf-8").read().split("PD_KEY_NAMES")[1]):
    KEY[name] = int(value)

K_SCROLL, K_LIST, K_VIEW, K_PRESSABLE, K_BUTTON, K_TEXT, K_ROW, K_COLUMN = 8, 9, 11, 12, 5, 4, 3, 2
K_SECTION_LIST, K_REFRESH, K_VIRTUAL_LIST, K_SWITCH = 18, 19, 26, 14


def x(value):
    return "x%08x" % struct.unpack("<I", struct.pack("<f", value))[0]


def f64hex(value):
    return "%016x" % struct.unpack("<Q", struct.pack("<d", value))[0]


def S(text):
    return "S:" + text.encode("utf-8").hex()


def Y(data):
    return "Y:" + bytes(data).hex()


def I(value):
    return "I:%d" % value


def F(value):
    return "F:" + f64hex(value)


def B(value):
    return "B:%d" % (1 if value else 0)


def u32(value):
    return struct.pack("<I", value)


def string_list(items):
    out = u32(len(items))
    for item in items:
        data = item.encode()
        out += u32(len(data)) + data
    return out


def sections(groups):
    out = u32(len(groups))
    for title, items in groups:
        data = title.encode()
        out += u32(len(data)) + data + u32(len(items))
        for item in items:
            data = item.encode()
            out += u32(len(data)) + data
    return out


def worklet():
    ops = []
    for _ in range(rng.randint(1, 5)):
        op = rng.choice([1, 2, 3, 4, 5, 6, 7, 8, 9])
        if op == 1:
            ops.append((1, []))
        elif op in (2, 3, 4, 5):
            ops.append((op, [rng.choice([0.0, 1.0, 0.5, 2.0, 100.0, -3.0])]))
        elif op == 6:
            ops.append((6, [rng.choice([0.0, 2.0, 300.0])]))
        elif op == 7:
            a = rng.choice([0.0, -1.0, 0.5])
            ops.append((7, [a, a + rng.choice([0.0, 1.0, 100.0, -1.0])]))
        elif op == 8:
            ops.append((8, [0.0, rng.choice([300.0, 0.0, 1000.0]), rng.uniform(-50, 50), rng.uniform(-50, 50)]))
        else:
            ops.append((rng.randint(0, 12), [1.0] * rng.randint(0, 5)))
    if rng.random() < 0.6:
        ops.insert(0, (1, []))
    out = b"PNW1" + struct.pack("<H", len(ops))
    for op, operands in ops:
        out += bytes([op, len(operands)])
        for operand in operands:
            out += struct.pack("<d", operand)
    if rng.random() < 0.05:
        out += b"\0"
    return out


EASINGS = ["spring:120:14:1", "spring:300:8:2:5", "spring:50:30:1", "in-out-quad", "ease-in-out-cubic", "in-quad",
           "linear", "ease", "ease-in", "ease-out", "ease-in-out", "ease-out-quad", "ease-in-cubic", "ease-out-back",
           "bezier:0.1:0.2:0.3:0.4", "spring:260:18:1", "nonsense", "decelerate:1.5", ""]


def keyframes():
    n = rng.choice([1, 2, 2, 3, 4])
    offsets = sorted(rng.sample([0.0, 0.25, 0.5, 0.75, 1.0], min(n, 5)))
    if rng.random() < 0.1:
        offsets = [0.5, 0.5]
    frames = []
    for offset in offsets:
        parts = ['"offset":%s' % rng.choice([repr(offset), str(offset)])]
        for name, low, high in [("opacity", 0, 1), ("translationX", -50, 50), ("translationY", -50, 50),
                                ("scaleX", 0.5, 1.5), ("scaleY", 0.5, 1.5), ("rotation", -90, 90),
                                ("translationXPercent", -100, 100)]:
            if rng.random() < 0.35:
                parts.append('"%s":%s' % (name, repr(round(rng.uniform(low, high), rng.choice([0, 2, 5])))))
        if rng.random() < 0.3:
            parts.append('"easing":"%s"' % rng.choice(EASINGS))
        frames.append("{" + ",".join(parts) + "}")
    return "[" + ",".join(frames) + "]"


TRACKS = ["opacity", "translateX", "translateY", "scaleX", "scaleY", "rotate", "scale", "borderRadius", "bogus"]


def step():
    value = rng.choice(["0", "1", "0.5", "50%", "-20", "2", "100%", "x"])
    r = rng.random()
    if r < 0.2:
        return "set(%s)" % value
    if r < 0.3:
        return "wait(%s)" % rng.choice(["50", "", "120"])
    if r < 0.75:
        args = [value, rng.choice(["", "100", "200", "0", "300"]), rng.choice(["", "linear", "ease-out", "spring:1"]),
                rng.choice(["", "0", "30"])]
        return "timing(%s)" % ",".join(args[: rng.randint(1, 4)])
    if r < 0.97:
        args = [value, rng.choice(["", "200", "100", "0"]), rng.choice(["", "10", "20"]), rng.choice(["", "1"]),
                rng.choice(["", "0", "5"]), rng.choice(["", "40"])]
        return "spring(%s)" % ",".join(args[: rng.randint(1, 6)])
    return "jump(1)"


def program():
    lines = ["pam-motion 1 id=%d iterations=%d" % (rng.randint(1, 4), rng.choice([1, 1, 2, -1, 0, 3]))]
    if rng.random() < 0.05:
        lines[0] = "pam-motion 2 id=1"
    for _ in range(rng.randint(1, 4)):
        lines.append("%d %s %s" % (rng.choice([0, 0, 1, 2]), rng.choice(TRACKS),
                                   " ".join(step() for _ in range(rng.randint(1, 3)))))
    return "\n".join(lines)


def drag_text(horizontal):
    lines = ["axis=%s" % ("x" if horizontal else "y")]
    if rng.random() < 0.6:
        lines.append("min=%d" % rng.choice([-200, -100, 0]))
    if rng.random() < 0.6:
        lines.append("max=%d" % rng.choice([0, 100, 200]))
    if rng.random() < 0.5:
        lines.append("rubber=%s" % rng.choice(["0", "0.3", "0.5", "1", "2"]))
    lines.append("snaps=%s" % rng.choice(["0", "0,100", "-100,0,100", "0,50%,100%", "0,-50%", "x,0,80"]))
    if rng.random() < 0.5:
        lines.append("settle=%s" % rng.choice(["spring:230:22:0.72", "timing:190:ease-out", "timing", "timing:50000",
                                               "spring:120:14:1"]))
    if rng.random() < 0.3:
        lines.append("settle.1=timing:120")
    if rng.random() < 0.2:
        lines.append("hold=%s" % rng.choice(["1", "0,2"]))
    if rng.random() < 0.6:
        lines.append("threshold=%d" % rng.choice([0, 20, 60]))
    if rng.random() < 0.6:
        lines.append("velocity=%d" % rng.choice([0, 300, 900]))
    if rng.random() < 0.3:
        lines.append("group=g%d" % rng.randint(1, 2))
    if rng.random() < 0.3:
        lines.append("touch=%d" % rng.choice([0, 20]))
    if rng.random() < 0.2:
        lines.append("snapOnRelease=0")
    for _ in range(rng.randint(0, 3)):
        prop = rng.choice(["opacity", "translateX", "translateY", "scale", "borderRadius", "rotate", "nope"])
        lines.append("%s=%s|%s|%s|%s" % (rng.choice(["drive", "drive", "driveRaw"]), rng.choice(["", "", "lbl"]), prop,
                                         rng.choice(["0,100", "0,50%", "-100,0,100", "0"]),
                                         rng.choice(["1,0", "0,1", "0,10%", "1,0.5,0", "1"])))
    if rng.random() < 0.3:
        lines.append("text=lbl|%d|%d|0,100|0,%d" % (rng.choice([1, 2, 3]), rng.choice([0, 1, 2, 5]), rng.choice([60, 7])))
    if rng.random() < 0.15:
        lines.append("driveUnbounded=1")
    return rng.choice(["\n", ";"]).join(lines)


def state_styles():
    states = []
    for state in rng.sample([1, 2, 3, 10, 11, 12, 5], rng.randint(1, 3)):
        props = []
        for key, value in rng.sample([("38", "0.5"), ("10", "4278190335"), ("11", "-1"), ("37", "4294967295"),
                                      ("74", "0.95"), ("72", "3"), ("999", "1"), ("35", "8"), ("10", "\"x\"")],
                                     rng.randint(1, 3)):
            props.append('"%s":%s' % (key, value))
        states.append('"%d":{%s}' % (state, ",".join(props)))
    if rng.random() < 0.3:
        states.append('"g":1')
    return "{" + ",".join(states) + "}"


def spec():
    lines = []
    if rng.random() < 0.9:
        lines.append("@property " + ",".join(rng.sample(["all", "opacity", "transform", "translate", "scale", "rotate",
                                                         "background-color", "color", "border-radius", "none"],
                                                        rng.randint(1, 3))))
    lines.append("@duration " + ",".join(rng.choice(["0", "120", "280", "60"]) for _ in range(rng.randint(1, 2))))
    if rng.random() < 0.7:
        lines.append("@timing " + ",".join(rng.choice(EASINGS[:-1]) for _ in range(rng.randint(1, 2))))
    if rng.random() < 0.4:
        lines.append("@delay " + rng.choice(["0", "40", "x"]))
    return "\n".join(lines)


class Gen:
    def __init__(self):
        self.lines = []
        self.nodes = {}  # id -> (parent, kind, frame)
        self.next_id = 2
        self.now = 0

    def props(self, pairs):
        return "%d %s" % (len(pairs), " ".join("%d %s" % (KEY[k], v) for k, v in pairs))

    def create(self, parent, kind, frame, pairs, index=0):
        node_id = self.next_id
        self.next_id += 1
        self.nodes[node_id] = (parent, kind, frame)
        return node_id, ["m create %d %d %d %d %s" % (node_id, parent, index, kind, self.props(pairs)),
                         "m layout %d %s" % (node_id, " ".join(x(v) for v in frame))]

    def press_props(self):
        pairs = []
        for name in ["OnPress", "OnPressIn", "OnPressOut", "OnLongPress", "OnDoubleTap", "OnHoverIn", "OnHoverOut",
                     "OnKeyDown", "OnKeyUp", "OnClickOutside", "OnPressMove", "OnTouchStart", "OnTouchEnd",
                     "OnTouchMove"]:
            if rng.random() < 0.4:
                pairs.append((name, B(True)))
        if rng.random() < 0.3:
            pairs.append(("PressOpacity", F(rng.choice([0.5, 0.2, 1.0]))))
        if rng.random() < 0.2:
            pairs.append(("PressScale", F(0.95)))
        if rng.random() < 0.2:
            pairs.append(("PressBackgroundColor", I(0xFF336699)))
        if rng.random() < 0.3:
            pairs.append(("NativeStateStyles", S(state_styles())))
        if rng.random() < 0.15:
            pairs.append(("Enabled", B(False)))
        if rng.random() < 0.1:
            pairs.append(("WindowDrag", B(True)))
        if rng.random() < 0.2:
            pairs.append(("PressDelayLongMs", I(rng.choice([300, 500]))))
        if rng.random() < 0.15:
            pairs.append(("PressDelayInMs", I(rng.choice([0, 100]))))
        if rng.random() < 0.15:
            pairs.append(("PressDoubleTapDelayMs", I(200)))
        if rng.random() < 0.15:
            pairs.append(("HitSlop", F(10.0)))
        if rng.random() < 0.1:
            pairs.append(("PressRetentionBottom", F(30.0)))
        if rng.random() < 0.15:
            pairs.append(("CaptureKeys", S(rng.choice(["Enter", "ArrowDown, ArrowUp", "Space,Tab", "*"]))))
            pairs.append(("OnKeyDown", B(True)))
        if rng.random() < 0.2:
            pairs.append(("BackgroundColor", I(rng.choice([0xFF2244AA, 0x80FFFFFF]))))
        if rng.random() < 0.2:
            pairs.append(("TestId", S("t%d" % rng.randint(1, 4))))
        return pairs

    def motion_props(self):
        pairs = []
        r = rng.random()
        if r < 0.15:
            pairs.append(("AnimationKind", I(rng.randint(1, 9))))
            if rng.random() < 0.5:
                pairs.append(("AnimationDurationMs", I(rng.choice([50, 240, 400]))))
        elif r < 0.35:
            pairs.append(("AnimationKeyframes", Y(keyframes().encode())))
            for name, values in [("AnimationIterations", [0, 1, 2]), ("AnimationFillMode", [1, 2, 4]),
                                 ("AnimationDelayMs", [0, 50]), ("AnimationPlayState", [1, 1, 2, 3]),
                                 ("AnimationDurationMs", [100, 300])]:
                if rng.random() < 0.4:
                    pairs.append((name, I(rng.choice(values))))
            if rng.random() < 0.3:
                pairs.append(("AnimationAutoReverse", B(True)))
        elif r < 0.5:
            pairs.append(("AnimationProgram", S(program())))
        elif r < 0.6:
            pairs.append(("WorkletProgram", Y(worklet())))
            pairs.append(("WorkletTarget", I(rng.randint(0, 6))))
            if rng.random() < 0.5:
                pairs.append(("WorkletIterations", I(rng.choice([0, 1, 2]))))
        elif r < 0.68:
            pairs.append(("ShimmerEnabled", B(rng.random() < 0.8)))
            if rng.random() < 0.5:
                pairs.append(("ShimmerDurationMs", I(rng.choice([300, 1200]))))
            if rng.random() < 0.3:
                pairs.append(("ShimmerGradientColor", I(rng.choice([0x59FFFFFF, 0x10203040, -1]))))
        if rng.random() < 0.35:
            pairs.append(("TransitionSpec", S(spec())))
        if rng.random() < 0.2:
            pairs.append(("AnimateChanges", B(True)))
        if rng.random() < 0.2:
            pairs.append(("AnimationRestartKey", I(rng.randint(0, 2))))
        if rng.random() < 0.3:
            pairs.append(("Opacity", F(rng.choice([1.0, 0.5]))))
        if rng.random() < 0.15:
            pairs.append(("BorderRadius", F(rng.choice([0.0, 8.0]))))
        if rng.random() < 0.5:
            pairs.append(("OnAnimationComplete", B(True)))
        return pairs

    def gesture_props(self, kind):
        pairs = [("GestureType", I(kind))]
        for name in ["OnGestureBegin", "OnGestureUpdate", "OnGestureEnd", "OnGestureCancel", "OnGestureSettle"]:
            if rng.random() < 0.8:
                pairs.append((name, B(True)))
        if rng.random() < 0.3:
            pairs.append(("GestureDirection", I(rng.randint(1, 7))))
        if rng.random() < 0.3:
            pairs.append(("GestureMinDistance", F(rng.choice([0.0, 4.0, 30.0]))))
        if rng.random() < 0.2:
            pairs.append(("GestureMinDurationMs", I(rng.choice([0, 200, 500]))))
        if rng.random() < 0.1:
            pairs.append(("GestureMinPointers", I(2)))
        if rng.random() < 0.1:
            pairs.append(("GestureEnabled", B(False)))
        if kind == 2 and rng.random() < 0.6:
            pairs.append(("GestureDrag", S(drag_text(rng.random() < 0.5))))
        if rng.random() < 0.45:
            pairs.append(("GestureNativeTransform", B(True)))
            for name, value in [("GestureNativeMinScale", F(0.5)), ("GestureNativeMaxScale", F(3.0)),
                                ("GestureNativeTranslationLimitX", F(40.0)), ("GestureNativeResetOnEnd", B(True)),
                                ("GestureNativeFocalZoom", B(True)), ("GestureNativeBounds", B(True)),
                                ("GestureNativeContentAspect", F(1.5))]:
                if rng.random() < 0.35:
                    pairs.append((name, value))
        return pairs

    def build(self):
        out = ["m root 1", "m create 1 0 0 %d 0" % K_VIEW, "m layout 1 %s %s %s %s" % (x(0), x(0), x(800), x(600))]
        self.nodes[1] = (0, K_VIEW, (0, 0, 800, 600))
        self.scrolls, self.pressables, self.gestures, self.motions, self.refreshes = [], [], [], [], []
        y = 0.0
        for _ in range(rng.randint(3, 7)):
            h = rng.choice([60.0, 120.0, 200.0, 240.0])
            if y + h > 600:
                break
            frame = (0.0, y, 800.0, h)
            r = rng.random()
            if r < 0.3:
                out += self.scroll_block(frame)
            elif r < 0.55:
                out += self.gesture_block(frame)
            elif r < 0.8:
                out += self.press_block(frame)
            else:
                out += self.motion_block(frame)
            y += h
        return out

    def press_block(self, frame):
        out = []
        holder, lines = self.create(1, rng.choice([K_ROW, K_VIEW]), frame, self.press_props() if rng.random() < 0.3 else [])
        out += lines
        n = rng.randint(1, 4)
        w = frame[2] / n
        for i in range(n):
            f = (frame[0] + i * w + 4, frame[1] + 4, w - 8, frame[3] - 8)
            node, lines = self.create(holder, rng.choice([K_PRESSABLE, K_BUTTON, K_BUTTON, K_VIEW, K_SWITCH]), f,
                                      self.press_props() + (self.motion_props() if rng.random() < 0.3 else []), i)
            out += lines
            self.pressables.append(node)
            if rng.random() < 0.5:
                child, lines = self.create(node, K_TEXT, (f[0] + 4, f[1] + 4, f[2] / 2, 20.0),
                                           [("Text", S("Go")), ("TestId", S("t%d" % rng.randint(1, 4)))]
                                           + self.press_props() * (rng.random() < 0.2))
                out += lines
                self.pressables.append(child)
        return out

    def motion_block(self, frame):
        out = []
        n = rng.randint(1, 3)
        w = frame[2] / n
        for i in range(n):
            f = (frame[0] + i * w, frame[1], w, frame[3])
            node, lines = self.create(1, K_VIEW, f, self.motion_props() + self.press_props() * (rng.random() < 0.3), i)
            out += lines
            self.motions.append(node)
        return out

    def gesture_block(self, frame):
        kind = rng.choice([1, 2, 2, 2, 3, 3, 4, 5, 6])
        node, out = self.create(1, K_VIEW, frame, self.gesture_props(kind))
        self.gestures.append(node)
        inner = node
        if rng.random() < 0.25:
            # A nested native-transform detector shares the innermost pose.
            inner, lines = self.create(node, K_VIEW, frame, self.gesture_props(rng.choice([3, 4, 2])))
            out += lines
            self.gestures.append(inner)
        target, lines = self.create(inner, K_VIEW, (frame[0] + 10, frame[1] + 5, frame[2] * 0.6, frame[3] - 10),
                                    self.motion_props() * (rng.random() < 0.2) + [("NativeRef", S("lbl"))] *
                                    (rng.random() < 0.3))
        out += lines
        if rng.random() < 0.4:
            label, lines = self.create(inner, K_TEXT, (frame[0] + 500, frame[1], 100, 20),
                                       [("NativeRef", S("lbl")), ("Text", S("0"))], 1)
            out += lines
        if rng.random() < 0.5:
            press, lines = self.create(target, K_PRESSABLE, (frame[0] + 20, frame[1] + 10, 80, 30), self.press_props())
            out += lines
            self.pressables.append(press)
        return out

    def scroll_block(self, frame):
        kind = rng.choice([K_SCROLL, K_SCROLL, K_VIRTUAL_LIST, K_VIRTUAL_LIST, K_LIST, K_SECTION_LIST])
        horizontal = rng.random() < 0.2
        pairs = []
        for name in ["OnScroll", "OnScrollBeginDrag", "OnScrollEndDrag", "OnMomentumScrollEnd", "OnEndReached",
                     "OnPageChange", "OnLayout"]:
            if rng.random() < 0.7:
                pairs.append((name, B(True)))
        if horizontal:
            pairs.append((rng.choice(["ScrollHorizontal", "ListHorizontal"]), B(True)))
        for name, value, p in [("ListInverted", B(True), 0.15), ("ScrollAnchorToEnd", B(True), 0.15),
                               ("ScrollMaintainVisibleContentPosition", B(True), 0.15),
                               ("ListStackFromEnd", B(True), 0.15), ("ListFollowEndOnResize", B(False), 0.1),
                               ("ListWindowed", B(True), 0.3), ("ScrollSnapInterval", F(50.0), 0.2),
                               ("EndReachedThreshold", F(rng.choice([0.0, 0.5, 2.0])), 0.3),
                               ("ScrollContentOffsetY", F(rng.choice([0.0, 100.0, 5000.0])), 0.2),
                               ("ScrollOffsetAnimationMs", I(200), 0.2), ("ListInitialScrollIndex", I(3), 0.15),
                               ("ScrollBothAxes", B(True), 0.1), ("ScrollEnabled", B(False), 0.05),
                               ("ListRowHeight", F(30.0), 0.2), ("TextColor", I(0xFF112233), 0.2),
                               ("ListActiveSection", S("a"), 0.15)]:
            if rng.random() < p:
                pairs.append((name, value))
        if kind == K_LIST:
            pairs.append(("Items", Y(string_list(["Item %d" % i for i in range(rng.randint(0, 30))]))))
        if kind == K_SECTION_LIST:
            pairs.append(("SectionItems", Y(sections([("A", ["a1", "a2"]), ("B", ["b%d" % i for i in range(12)])]))))
        holder_parent = 1
        out = []
        if rng.random() < 0.3:
            refresh, lines = self.create(1, K_REFRESH, frame, [("OnRefresh", B(True))] +
                                         [(n, v) for n, v in [("Refreshing", B(True)), ("TintColor", I(0xFF0000FF)),
                                                              ("RefreshProgressBackgroundColor", I(0xFFFFFFFF)),
                                                              ("RefreshIndicatorSize", I(2)),
                                                              ("RefreshColors", S("4278190335,1")),
                                                              ("RefreshEnabled", B(False))] if rng.random() < 0.25])
            out += lines
            self.refreshes.append(refresh)
            holder_parent = refresh
        node, lines = self.create(holder_parent, kind, frame, pairs)
        out += lines
        self.scrolls.append((node, horizontal))
        if kind in (K_LIST, K_SECTION_LIST):
            return out
        rows = rng.randint(0, 25)
        content = node
        if kind == K_SCROLL and rng.random() < 0.5:
            content, lines = self.create(node, K_COLUMN, (frame[0], frame[1], frame[2], max(frame[3], rows * 40.0)), [])
            out += lines
        pos = frame[0] if horizontal else frame[1]
        for i in range(rows):
            extent = rng.choice([40.0, 40.0, 60.0, 25.5])
            f = (pos, frame[1], extent, frame[3]) if horizontal else (frame[0], pos, frame[2], extent)
            rp = []
            r = rng.random()
            if r < 0.1:
                rp.append(("StickyHeader", B(True)))
            elif r < 0.18:
                rp += [("PositionType", I(4)), (rng.choice(["Top", "Bottom", "Left"]), F(rng.choice([0.0, 10.0])))]
            elif r < 0.28:
                rp += [("ListPlaceholder", B(True)), ("ListPlaceholderRows", I(rng.randint(1, 5)))]
            if rng.random() < 0.2:
                rp.append(("ListSection", S(rng.choice(["a", "b"]))))
            if rng.random() < 0.3:
                rp.append(("TestId", S("t%d" % rng.randint(1, 4))))
            if rng.random() < 0.2:
                rp.append(("OnLayout", B(True)))
            row, lines = self.create(content, K_VIEW, f, rp + self.press_props() * (rng.random() < 0.2), i)
            out += lines
            if rng.random() < 0.2:
                self.pressables.append(row)
            pos += extent
        return out

    # ---- inputs -------------------------------------------------------------------

    def point_in(self, node):
        if node not in self.nodes:
            return rng.uniform(0, 800), rng.uniform(0, 600)
        fx, fy, fw, fh = self.nodes[node][2]
        return fx + rng.uniform(-5, fw + 5), fy + rng.uniform(-5, fh + 5)

    def advance(self, ms):
        self.now += ms
        self.lines.append("t %d" % self.now)
        self.lines.append("tick")
        self.lines.append("wake")

    def ptr(self, phase, px, py, button=0, clicks=1, mods=(0, 0, 0, 0)):
        self.lines.append("ptr %d %s %s %d %d %d %d %d %d" % (phase, x(px), x(py), button, *mods, clicks))

    def drag(self):
        target = rng.choice(self.gestures + self.pressables + [1]) if (self.gestures or self.pressables) else 1
        px, py = self.point_in(target)
        self.ptr(0, px, py, rng.choice([0, 0, 0, 1]), rng.choice([1, 1, 2]))
        steps = rng.randint(0, 12)
        dx, dy = rng.uniform(-40, 40), rng.uniform(-40, 40)
        for _ in range(steps):
            self.advance(rng.choice([8, 16, 16, 33]))
            px += dx * rng.uniform(0.5, 1.5)
            py += dy * rng.uniform(0.5, 1.5)
            self.ptr(2, px, py)
            if rng.random() < 0.3:
                self.lines.append("flush")
        self.advance(rng.choice([0, 16, 600]))
        if rng.random() < 0.9:
            self.ptr(rng.choice([1, 1, 1, 3, 4]), px, py, rng.choice([0, 0, 1]))
        self.lines.append("flush")
        self.lines.append("out")

    def hover(self):
        for _ in range(rng.randint(1, 6)):
            node = rng.choice(self.pressables + [1])
            px, py = self.point_in(node)
            self.ptr(2, px, py)
            self.advance(16)
        if rng.random() < 0.3:
            self.ptr(4, 0.0, 0.0)
        self.lines.append("out")

    def wheel(self):
        node = rng.choice([s for s, _ in self.scrolls] + self.gestures + [1])
        px, py = self.point_in(node)
        control = 1 if rng.random() < 0.25 else 0
        for _ in range(rng.randint(1, 8)):
            self.lines.append("wheel %s %s %s %s %d" % (x(px), x(py), x(rng.choice([0.0, 0.0, 20.0, -15.5])),
                                                        x(rng.choice([40.0, -40.0, 120.0, 3.25, 0.0])), control))
            self.advance(rng.choice([16, 50]))
            self.lines.append("out")
        self.advance(200)
        self.lines.append("out")

    def momentum(self):
        if not self.scrolls:
            return
        node, horizontal = rng.choice(self.scrolls)
        offset = rng.uniform(0, 300)
        velocity = rng.uniform(-60, 60)
        for _ in range(rng.randint(2, 20)):
            offset = max(0.0, offset + velocity)
            velocity *= rng.choice([0.85, 0.9, 0.95])
            ox, oy = (offset, 0.0) if horizontal else (0.0, offset)
            self.lines.append("scroll %d %s %s" % (node, x(ox), x(oy)))
            self.advance(16)
            if rng.random() < 0.5:
                self.lines.append("flush")
        self.lines.append("flush")
        self.lines.append("out")
        self.advance(rng.choice([150, 300]))
        self.lines.append("out")

    def trackpad(self):
        node = rng.choice(self.gestures + [1])
        px, py = self.point_in(node)
        op = rng.choice(["magnify", "rotate"])
        self.lines.append("%s %s %s 0 %s" % (op, x(px), x(py), x(1.0)))
        value = 1.0 if op == "magnify" else 0.0
        for _ in range(rng.randint(1, 10)):
            value += rng.uniform(-0.3, 0.4)
            self.lines.append("%s %s %s 1 %s" % (op, x(px + rng.uniform(-3, 3)), x(py), x(value)))
            self.advance(16)
        self.lines.append("%s %s %s %d %s" % (op, x(px), x(py), rng.choice([2, 2, 3]), x(value)))
        self.lines.append("out")
        for _ in range(rng.randint(0, 14)):
            self.advance(16)
        self.lines.append("out")

    def keys(self):
        for _ in range(rng.randint(1, 8)):
            name = rng.choice(["Tab", "Tab", "Tab", "Enter", " ", "Escape", "ArrowDown", "ArrowUp", "F5", "r", "a",
                               "Shift", "Home", "End", "PageDown"])
            mods = (int(rng.random() < 0.2), int(rng.random() < 0.15), int(rng.random() < 0.05), 0)
            repeat = int(rng.random() < 0.1)
            self.lines.append("key 1 %d %s %d %d %d %d" % (repeat, S(name), *mods))
            self.lines.append("out")
            if rng.random() < 0.6:
                self.lines.append("key 0 0 %s %d %d %d %d" % (S(name), *mods))
            self.advance(rng.choice([16, 100]))
            self.lines.append("out")

    def focus(self):
        node = rng.choice(self.pressables + [1, 9999])
        self.lines.append("focus %d %d" % (node, rng.randint(0, 1)))
        self.lines.append("out")

    def targeted(self):
        r = rng.random()
        if r < 0.4 and self.scrolls:
            node = rng.choice(self.scrolls)[0]
            pairs = [("ScrollRequest", I(rng.randint(1, 1000)))]
            pairs += rng.choice([[("ScrollTargetTestId", S("t%d" % rng.randint(1, 4)))],
                                 [("ScrollTargetOffset", F(rng.choice([0.0, 80.0, 400.0, -1.0])))], []])
            if rng.random() < 0.5:
                pairs.append(("ScrollTargetAlignment", I(rng.randint(1, 3))))
            if rng.random() < 0.6:
                pairs.append(("ScrollAnimated", B(True)))
            if rng.random() < 0.3:
                pairs = [("ScrollOffsetAnimationMs", I(rng.choice([0, 200]))),
                         ("ScrollContentOffsetY", F(rng.choice([0.0, 60.0, 300.0]))),
                         ("ScrollContentOffsetX", F(rng.choice([0.0, 60.0])))]
            if rng.random() < 0.2:
                pairs = [("ListActiveSection", S(rng.choice(["a", "b", ""])))]
            if rng.random() < 0.1:
                pairs = [("Items", Y(string_list(["n%d" % i for i in range(rng.randint(0, 6))]))),
                         ("ListRowHeight", F(rng.choice([20.0, 48.0])))]
        elif r < 0.65 and self.gestures:
            node = rng.choice(self.gestures)
            pairs = rng.choice([[("GestureDragSnapIndex", I(rng.randint(-1, 3)))],
                                [("GestureNativeResetKey", I(rng.randint(0, 3)))],
                                [("GestureDrag", S(drag_text(rng.random() < 0.5)))],
                                [("GestureEnabled", B(rng.random() < 0.7))]])
        elif r < 0.9 and self.motions + self.pressables:
            node = rng.choice(self.motions + self.pressables)
            pairs = [("TransitionSpec", S(spec()))] if rng.random() < 0.4 else []
            pairs += rng.sample([("Opacity", F(rng.choice([0.0, 0.3, 1.0]))), ("TranslationX", F(rng.uniform(-40, 40))),
                                 ("TranslationY", F(rng.uniform(-40, 40))), ("ScaleX", F(rng.choice([1.0, 1.2]))),
                                 ("ScaleY", F(0.8)), ("Rotation", F(rng.choice([0.0, 45.0]))),
                                 ("BackgroundColor", I(rng.choice([0xFF00FF00, 0xFF0000FF, 0x00000000]))),
                                 ("TextColor", I(0xFFFF0000)), ("BorderColor", I(0xFF00FFFF)),
                                 ("BorderRadius", F(rng.choice([0.0, 12.0]))), ("AnimationRestartKey", I(rng.randint(0, 3))),
                                 ("AnimationPlayState", I(rng.randint(1, 3))), ("AnimateChanges", B(True))],
                                rng.randint(1, 3))
        elif self.refreshes:
            node = rng.choice(self.refreshes)
            pairs = [("Refreshing", B(rng.random() < 0.5))]
        else:
            return []
        return ["m update %d %d %s" % (node, KEY[name], value) for name, value in pairs]

    def mutate(self):
        if rng.random() < 0.6:
            batch = self.targeted()
            if batch:
                self.lines.append("apply %d" % len(batch))
                self.lines.extend(batch)
                self.lines.append("out")
                for _ in range(rng.randint(0, 25)):
                    self.advance(16)
                self.lines.append("flush")
                self.lines.append("out")
                return
        batch = []
        for _ in range(rng.randint(1, 5)):
            r = rng.random()
            ids = sorted(self.nodes)
            node = rng.choice(ids)
            if r < 0.45:
                name, value = rng.choice(self.motion_props() + self.press_props() + [
                    ("Opacity", F(rng.choice([0.0, 0.3, 1.0]))), ("TranslationX", F(rng.uniform(-40, 40))),
                    ("ScaleX", F(1.2)), ("Rotation", F(45.0)), ("BackgroundColor", I(rng.choice([0xFF00FF00, 0xFF0000FF]))),
                    ("BorderRadius", F(12.0)), ("TextColor", I(0xFFFF0000)), ("ScrollRequest", I(rng.randint(1, 4))),
                    ("ScrollTargetTestId", S("t%d" % rng.randint(1, 4))), ("ScrollTargetOffset", F(80.0)),
                    ("ScrollTargetAlignment", I(rng.randint(1, 3))), ("ScrollAnimated", B(True)),
                    ("ScrollContentOffsetY", F(150.0)), ("GestureDragSnapIndex", I(rng.randint(-1, 2))),
                    ("GestureNativeResetKey", I(rng.randint(0, 3))), ("Refreshing", B(rng.random() < 0.5)),
                    ("ListActiveSection", S(rng.choice(["a", "b"]))), ("AnimationRestartKey", I(rng.randint(0, 3))),
                    ("AnimationPlayState", I(rng.randint(1, 3))), ("StickyHeader", B(True)),
                    ("Items", Y(string_list(["n%d" % i for i in range(rng.randint(0, 6))])))]
                    + (self.gesture_props(rng.randint(1, 6)) if rng.random() < 0.2 else []))
                batch.append("m update %d %d %s" % (node, KEY[name], "N" if rng.random() < 0.1 else value))
            elif r < 0.75:
                fx, fy, fw, fh = self.nodes[node][2]
                frame = (fx + rng.choice([0.0, 10.0]), fy + rng.choice([0.0, 20.0, -20.0]), fw,
                         fh + rng.choice([0.0, 100.0, -20.0, 400.0]))
                frame = (frame[0], frame[1], frame[2], max(frame[3], 0.0))
                self.nodes[node] = (self.nodes[node][0], self.nodes[node][1], frame)
                batch.append("m layout %d %s" % (node, " ".join(x(v) for v in frame)))
            elif r < 0.85 and node != 1:
                batch.append("m remove %d" % node)
                gone = {node}
                for other in sorted(self.nodes):
                    if self.nodes[other][0] in gone:
                        gone.add(other)
                for other in gone:
                    self.nodes.pop(other, None)
                self.pressables = [p for p in self.pressables if p in self.nodes]
                self.gestures = [g for g in self.gestures if g in self.nodes]
                self.scrolls = [s for s in self.scrolls if s[0] in self.nodes]
            else:
                parent = rng.choice(sorted(self.nodes))
                node, lines = self.create(parent, rng.choice([K_VIEW, K_PRESSABLE, K_TEXT]),
                                          self.nodes[parent][2], self.press_props() + self.motion_props(),
                                          rng.randint(0, 3))
                batch += lines
                self.pressables.append(node)
        self.lines.append("apply %d" % len(batch))
        self.lines.extend(batch)
        self.lines.append("out")

    def script(self):
        self.lines.append("session")
        self.lines.append("env %d %d %s %s" % (int(rng.random() < 0.15), int(rng.random() < 0.3), x(800.0), x(600.0)))
        mutations = self.build()
        self.lines.append("apply %d" % len(mutations))
        self.lines.extend(mutations)
        self.lines.append("flush")
        self.lines.append("out")
        self.lines.append("query")
        for _ in range(rng.randint(6, 30)):
            r = rng.random()
            if r < 0.3:
                self.drag()
            elif r < 0.38:
                self.hover()
            elif r < 0.48:
                self.wheel()
            elif r < 0.58:
                self.momentum()
            elif r < 0.66:
                self.trackpad()
            elif r < 0.76:
                self.keys()
            elif r < 0.8:
                self.focus()
                if rng.random() < 0.2:
                    self.lines.append("dark %d" % rng.randint(0, 1))
            elif r < 0.95:
                self.mutate()
            else:
                for _ in range(rng.randint(1, 30)):
                    self.advance(rng.choice([16, 16, 33, 250]))
                self.lines.append("flush")
                self.lines.append("out")
            if rng.random() < 0.15:
                self.lines.append("query")
        for _ in range(10):
            self.advance(100)
        self.lines.append("flush")
        self.lines.append("out")
        self.lines.append("query")
        self.lines.append("endsession")
        return self.lines


for _ in range(COUNT):
    for line in Gen().script():
        sys.stdout.write(line + "\n")
