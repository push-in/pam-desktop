#!/usr/bin/env python3
"""Writes seeded parity scene scripts for the presenters (stage 5c): trees
of navigation hosts, tab hosts and modals driven through commits, frame
ticks, tab selections, sheet drags, Escape and backdrop presses, replayed by
the C driver and the Rust recorder (presenters.inc / recorder presenters.rs).

Usage: python3 gen_presenter_cases.py <pd_keys.h> <seed> <count> > cases.txt
"""
import json
import random
import re
import struct
import sys

KEYS_HEADER, SEED, COUNT = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
rng = random.Random(SEED)

KEY = {}
for name, value in re.findall(r"X\((\w+), (\d+)\)", open(KEYS_HEADER, encoding="utf-8").read().split("PD_KEY_NAMES")[1]):
    KEY[name] = int(value)

COLUMN, TEXT, BUTTON, INPUT, IMAGE, SCROLL, VIEW, PRESSABLE, MODAL = 2, 4, 5, 6, 7, 8, 11, 12, 15
IMAGE_BACKGROUND, NAV, LIST, TAB = 16, 25, 9, 30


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


WORDS = ["Home", "Início", "Ação", "Σύνολο", "日本語", "😀 Fun", "x" * 70, "", "a|b", "Detalhe", "ﬁne", "é"]


def color():
    return rng.choice([0xFF000000, 0xFFFFFFFF, 0x52000000, 0xB3020618, 0xF2020618, 0x0DFFFFFF, 0x80FF0000, 0,
                       0xFF336699, rng.randint(0, 0xFFFFFFFF), -1])


def props(entries):
    tokens = []
    for name, value in entries:
        tokens.append(str(KEY[name]))
        tokens.append(value)
    return "%d %s" % (len(entries), " ".join(tokens))


def shadows():
    return rng.choice(["[[0,24,64,0,%d]]" % 0xAD000000, "[[0,2,8,0,%d,0]]" % 0x40000000, "[]",
                       "[[0,2,8,0,%d,1]]" % 0x40000000, "[[0,1,2,0,1,0],[0,4,8,0,2,0]]", "bad"])


def snap_bytes():
    values = [rng.choice([0.25, 0.5, 0.9, 1.0, 0.0, 1.5, float("nan"), 0.33]) for _ in range(rng.randint(0, 4))]
    count = rng.choice([len(values), len(values), 20, 0, max(0, len(values) - 1)])
    data = struct.pack("<H", count) + b"".join(struct.pack("<d", v) for v in values)
    return Y(data if rng.random() < 0.9 else data[:1])


def tab_items():
    if rng.random() < 0.08:
        return S(rng.choice(["not json", "{}", "[1,2]", ""]))
    items = []
    for _ in range(rng.randint(0, 5)):
        entry = {"name": "t%d" % rng.randint(0, 9)}
        if rng.random() < 0.9:
            entry["label"] = rng.choice(WORDS)
        if rng.random() < 0.4:
            entry["badge"] = rng.choice(["3", "", "99+", "novidades-demais", "Σ"])
        items.append(entry)
    return S(json.dumps(items, ensure_ascii=False))


def detents():
    return S(rng.choice(["0.5,1", " 0.25 , 0.75,1", "x,0.4", "", "nan", "2", "0.5"]))


def shared_config():
    choice = rng.random()
    if choice < 0.3:
        return None
    config = {}
    for key, values in [("durationMs", [0, 120, 320, 5000, -4, 250.7]), ("easing", [1, 2, 3, 4, 9]),
                        ("returnDurationMs", [190, 0]), ("returnEasing", [1, 3, 4]),
                        ("resizeMode", [1, 2, 3, 1.5]), ("crossFade", [True, False, 1]),
                        ("stiffness", [0, 220, 5000, 80]), ("damping", [0.5, 0.82, 2, 0.001]),
                        ("mass", [1, 0.01, 3])]:
        if rng.random() < 0.35:
            config[key] = rng.choice(values)
    return S(json.dumps(config) if rng.random() < 0.9 else "{bad")


class Gen:
    def __init__(self):
        self.lines = []
        self.next_id = 2
        self.parent = {1: 0}
        self.children = {1: []}
        self.kind = {1: COLUMN}
        self.frames = {1: (0.0, 0.0, 400.0, 300.0)}
        self.navs, self.tabs, self.modals = [], [], []
        self.revision = {}
        self.grip = {}
        self.now = 0
        self.batch = []

    def new_id(self):
        node_id = self.next_id
        self.next_id += 1
        return node_id

    def create(self, parent, kind, entries, frame, node_id=None):
        node_id = node_id or self.new_id()
        index = len(self.children[parent])
        self.children[parent].append(node_id)
        self.children[node_id] = []
        self.parent[node_id] = parent
        self.kind[node_id] = kind
        self.frames[node_id] = frame
        self.batch.append("m create %d %d %d %d %s" % (node_id, parent, index, kind, props(entries)))
        self.batch.append("m layout %d %s" % (node_id, " ".join(x(v) for v in frame)))
        return node_id

    def remove(self, node_id):
        self.batch.append("m remove %d" % node_id)
        parent = self.parent.get(node_id)
        stack = [node_id]
        while stack:
            current = stack.pop()
            stack.extend(self.children.pop(current, []))
            for group in (self.navs, self.tabs, self.modals):
                if current in group:
                    group.remove(current)
            self.parent.pop(current, None)
        if parent in self.children and node_id in self.children[parent]:
            self.children[parent].remove(node_id)

    def update(self, node_id, name, value):
        self.batch.append("m update %d %d %s" % (node_id, KEY[name], value))

    def layout(self, node_id, frame):
        self.frames[node_id] = frame
        self.batch.append("m layout %d %s" % (node_id, " ".join(x(v) for v in frame)))

    def commit(self, settle=True):
        if self.batch:
            self.lines.append("apply %d" % len(self.batch))
            self.lines.extend(self.batch)
            self.batch = []
        if settle:
            self.lines.append("p_settle")

    def area(self):
        return rng.choice([(0.0, 0.0, 400.0, 300.0), (0.0, 40.0, 400.0, 260.0), (20.0, 20.0, 360.0, 240.0),
                           (0.0, 0.0, 400.0, 300.0), (rng.uniform(0, 50), rng.uniform(0, 50), rng.uniform(80, 400),
                                                      rng.uniform(60, 300))])

    def content(self, parent, frame, depth=0):
        """A few boxes inside a route, a tab scene or a modal."""
        x0, y0, w, h = frame
        for _ in range(rng.randint(0, 3 if depth == 0 else 2)):
            kind = rng.choice([VIEW, COLUMN, TEXT, BUTTON, IMAGE, IMAGE, PRESSABLE, SCROLL, INPUT, IMAGE_BACKGROUND])
            entries = []
            if rng.random() < 0.5:
                entries.append(("SharedTransitionTag", S(rng.choice(["hero", "avatar", "card", ""]))))
            if rng.random() < 0.3:
                config = shared_config()
                if config:
                    entries.append(("SharedTransitionConfig", config))
            if rng.random() < 0.4:
                entries.append(("BackgroundColor", I(color())))
            if rng.random() < 0.2:
                entries.append(("BorderRadius", F(rng.choice([0.0, 8.0, 24.0]))))
            if kind in (TEXT, BUTTON):
                entries.append(("Text", S(rng.choice(WORDS))))
            if kind in (IMAGE, IMAGE_BACKGROUND) and rng.random() < 0.7:
                entries.append(("Source", S(rng.choice(["https://a/x.png", "asset://b.png"]))))
            if rng.random() < 0.25:
                entries.append(("OnRouteCovered", B(True)))
            if rng.random() < 0.2:
                entries.append(("OnRouteFocused", B(True)))
            entries.sort(key=lambda e: KEY[e[0]])
            child_frame = (x0 + rng.choice([0.0, 10.0, 16.5]), y0 + rng.uniform(0, max(1.0, h - 40)),
                           rng.choice([w, 100.0, 48.0, 0.0]), rng.choice([40.0, 120.0, 61.0]))
            child = self.create(parent, kind, entries, child_frame)
            if depth < 2 and kind in (VIEW, COLUMN, SCROLL) and rng.random() < 0.5:
                self.content(child, child_frame, depth + 1)

    def route(self, host):
        frame = self.frames[host]
        entries = []
        if rng.random() < 0.2:
            entries.append(("OnRouteCovered", B(True)))
        route = self.create(host, COLUMN, entries, frame)
        self.content(route, frame)
        return route

    def navigation_host(self, parent):
        frame = self.area()
        revision = rng.randint(0, 3)
        entries = [("NavigationRevision", I(revision))]
        optional = [
            ("NavigationOperation", lambda: I(rng.choice([1, 2, 3, 4, 5]))),
            ("NavigationTransition", lambda: I(rng.randint(1, 14))),
            ("NavigationDurationMs", lambda: I(rng.choice([0, 120, 240, 3000, -5]))),
            ("NavigationPresentation", lambda: I(rng.randint(1, 8))),
            ("NavigationSheetDetents", detents),
            ("NavigationSheetInitialDetentIndex", lambda: I(rng.choice([0, 1, 2, 3, -1]))),
            ("NavigationSheetCornerRadius", lambda: F(rng.choice([0.0, 12.0, -3.0]))),
            ("NavigationHeaderShown", lambda: B(rng.random() < 0.7)),
            ("NavigationTitle", lambda: S(rng.choice(WORDS))),
            ("NavigationHeaderTransparent", lambda: B(rng.random() < 0.3)),
            ("NavigationHeaderBackgroundColor", lambda: I(color())),
            ("NavigationHeaderTintColor", lambda: I(color())),
            ("NavigationHeaderShadowVisible", lambda: B(rng.random() < 0.5)),
            ("NavigationHeaderSearchEnabled", lambda: B(rng.random() < 0.4)),
            ("NavigationHeaderSearchPlaceholder", lambda: S(rng.choice(WORDS))),
            ("NavigationGestureEnabled", lambda: B(rng.random() < 0.7)),
            ("OnAnimationComplete", lambda: B(True)),
            ("LayoutDirection", lambda: I(rng.choice([1, 2]))),
        ]
        for name, make in optional:
            if rng.random() < 0.45:
                entries.append((name, make()))
        entries.sort(key=lambda e: KEY[e[0]])
        host = self.create(parent, NAV, entries, frame)
        self.navs.append(host)
        self.revision[host] = revision
        for _ in range(rng.randint(1, 3)):
            self.route(host)
        return host

    def tab_host(self, parent):
        frame = self.area()
        entries = [("TabItems", tab_items())]
        optional = [
            ("TabPosition", lambda: I(rng.choice([1, 2, 3, 4]))),
            ("TabSelectedIndex", lambda: I(rng.choice([1, 2, 3, 0, 40]))),
            ("TabActiveColor", lambda: I(color())),
            ("TabInactiveColor", lambda: I(color())),
            ("TabBackgroundColor", lambda: I(color())),
            ("TabIndicatorColor", lambda: I(color())),
            ("OnChange", lambda: B(True)),
        ]
        for name, make in optional:
            if rng.random() < 0.5:
                entries.append((name, make()))
        entries.sort(key=lambda e: KEY[e[0]])
        host = self.create(parent, TAB, entries, frame)
        self.tabs.append(host)
        for _ in range(rng.randint(0, 4)):
            scene = self.create(host, COLUMN, [], frame)
            self.content(scene, frame)
        return host

    def modal(self, parent):
        window = (0.0, 0.0, 400.0, 300.0)
        entries = []
        optional = [
            ("Visible", lambda: B(rng.random() < 0.8)),
            ("ModalPresentation", lambda: I(rng.choice([1, 2, 3, 3, 3, 4]))),
            ("ModalAnimationType", lambda: I(rng.choice([1, 2, 3, 4]))),
            ("ModalBackdropColor", lambda: I(color())),
            ("BackdropBlurRadius", lambda: F(rng.choice([0.0, 8.0, -2.0]))),
            ("ModalTransparent", lambda: B(rng.random() < 0.2)),
            ("BottomSheetSnapPoints", snap_bytes),
            ("BottomSheetIndex", lambda: I(rng.choice([0, 1, 2, -1, 9]))),
            ("BottomSheetDismissible", lambda: B(rng.random() < 0.8)),
            ("BottomSheetBackdropDismiss", lambda: B(rng.random() < 0.8)),
            ("BottomSheetHandleVisible", lambda: B(rng.random() < 0.8)),
            ("BottomSheetDragEnabled", lambda: B(rng.random() < 0.85)),
            ("BottomSheetCornerRadius", lambda: F(rng.choice([20.0, 0.0, 300.0, 12.5]))),
            ("OnModalShow", lambda: B(True)),
            ("OnModalDismiss", lambda: B(True)),
            ("OnModalRequestClose", lambda: B(True)),
            ("OnBottomSheetChange", lambda: B(True)),
            ("OnBottomSheetDismiss", lambda: B(True)),
            ("OnNativeEvent", lambda: B(True)),
            ("WindowSurface", lambda: B(True)),
        ]
        for name, make in optional:
            if rng.random() < (0.08 if name == "WindowSurface" else 0.55):
                entries.append((name, make()))
        entries.sort(key=lambda e: KEY[e[0]])
        modal = self.create(parent, MODAL, entries, window)
        self.modals.append(modal)
        sheet = rng.random() < 0.5
        content_frame = (0.0, rng.choice([120.0, 150.0, 60.0]), 400.0, rng.choice([180.0, 150.0, 240.0])) if sheet \
            else (100.0, 50.0, 200.0, 150.0)
        content_entries = []
        if rng.random() < 0.6:
            content_entries.append(("BackgroundColor", I(color())))
        if rng.random() < 0.5:
            content_entries.append(("BoxShadows", S(shadows())))
        if rng.random() < 0.3:
            content_entries.append(("BorderRadius", F(8.0)))
        if rng.random() < 0.15:
            content_entries.append(("Overflow", I(2)))
        content_entries.sort(key=lambda e: KEY[e[0]])
        wrapper = None
        if rng.random() < 0.5:
            wrapper = self.create(modal, COLUMN, [], window)
        self.grip[modal] = window[1] if wrapper else content_frame[1]
        content = self.create(wrapper or modal, rng.choice([COLUMN, VIEW, SCROLL]), content_entries, content_frame)
        for _ in range(rng.randint(0, 3)):
            kind = rng.choice([VIEW, VIEW, PRESSABLE, SCROLL, TEXT])
            inner = [("BackgroundColor", I(rng.choice([0x0DFFFFFF, 0xFFFFFFFF, 0x80000000, 0])))]
            if rng.random() < 0.2:
                inner.append(("ZIndex", I(rng.choice([0, 2]))))
            if rng.random() < 0.15:
                inner.append(("Overflow", I(2)))
            inner.sort(key=lambda e: KEY[e[0]])
            child_frame = (content_frame[0] + 10.0, content_frame[1] + rng.uniform(0, 100), 80.0, 40.0)
            child = self.create(content, kind, inner, child_frame)
            if kind == VIEW and rng.random() < 0.4:
                self.create(child, VIEW, [("BackgroundColor", I(0x0DFFFFFF))],
                            (child_frame[0] + 2, child_frame[1] + 2, 20.0, 20.0))
        return modal

    def tree(self):
        self.lines.append("apply 3")
        self.lines.append("m root 1")
        self.lines.append("m create 1 0 0 2 0 ")
        self.lines.append("m layout 1 %s" % " ".join(x(v) for v in self.frames[1]))
        builders = [self.navigation_host, self.tab_host, self.modal]
        for _ in range(rng.randint(1, 4)):
            parent = 1
            if rng.random() < 0.25 and self.tabs:
                tab = rng.choice(self.tabs)
                if self.children[tab]:
                    parent = rng.choice(self.children[tab])
            elif rng.random() < 0.2 and self.navs:
                nav = rng.choice(self.navs)
                if self.children[nav]:
                    parent = rng.choice(self.children[nav])
            rng.choice(builders)(parent)
        self.commit()

    # ---- random work -------------------------------------------------------------

    def navigate(self):
        if not self.navs:
            return
        host = rng.choice(self.navs)
        operation = rng.choice([2, 2, 3, 3, 4, 1, 5])
        routes = list(self.children.get(host, []))
        if operation in (2, 4):
            self.route(host)
            if operation == 4 and len(routes) >= 1 and rng.random() < 0.5:
                pass  # PHP releases the replaced route after AnimationComplete
        self.update(host, "NavigationOperation", I(operation))
        if rng.random() < 0.4:
            self.update(host, "NavigationTransition", I(rng.randint(1, 14)))
        if rng.random() < 0.2:
            self.update(host, "NavigationPresentation", I(rng.randint(1, 8)))
        if rng.random() < 0.15:
            self.update(host, "NavigationDurationMs", I(rng.choice([0, 120, 240])))
        self.revision[host] += rng.choice([1, 1, 1, 0])
        self.update(host, "NavigationRevision", I(self.revision[host]))
        self.commit()

    def release(self):
        """PHP releases a route that left (after a pop or a replace)."""
        if not self.navs:
            return
        host = rng.choice(self.navs)
        routes = self.children.get(host, [])
        if len(routes) > 1:
            self.remove(rng.choice([routes[-1], routes[0]]))
            self.commit()

    def tick(self):
        self.now += rng.choice([0, 16, 16, 33, 60, 120, 250, 400])
        self.lines.append("p_tick %d" % self.now)

    def touch_tabs(self):
        if not self.tabs:
            return
        host = rng.choice(self.tabs)
        r = rng.random()
        if r < 0.4:
            self.lines.append("p_select %d %d" % (host, rng.choice([0, 1, 2, 3, 6])))
            self.lines.append("p_settle")
        elif r < 0.6:
            self.update(host, "TabSelectedIndex", I(rng.choice([1, 2, 3, 0])))
            self.commit()
        elif r < 0.75:
            self.update(host, "TabItems", tab_items())
            self.commit()
        elif r < 0.85:
            self.update(host, rng.choice(["TabActiveColor", "TabInactiveColor", "TabBackgroundColor",
                                          "TabIndicatorColor", "TabPosition"]),
                        I(rng.choice([color(), 1, 2, 3])))
            self.commit()
        else:
            scene = self.create(host, COLUMN, [], self.frames[host])
            self.content(scene, self.frames[host])
            self.commit()

    def touch_modal(self):
        if not self.modals:
            return
        modal = rng.choice(self.modals)
        r = rng.random()
        if r < 0.3:
            self.update(modal, "Visible", B(rng.random() < 0.5))
            self.commit()
        elif r < 0.45:
            self.lines.append("p_close_top")
            self.lines.append("p_settle")
        elif r < 0.55:
            self.lines.append("p_backdrop %d" % modal)
            self.lines.append("p_settle")
        elif r < 0.8:
            self.drag()
        elif r < 0.9:
            self.update(modal, rng.choice(["ModalBackdropColor", "BackdropBlurRadius", "ModalPresentation",
                                           "BottomSheetCornerRadius", "BottomSheetHandleVisible",
                                           "ModalTransparent"]),
                        rng.choice([I(color()), F(8.0), I(3), I(2), B(True), B(False)]))
            self.commit()
        else:
            content = self.children.get(modal, [])
            if content:
                node = rng.choice(content)
                self.lines.append("scroll_offset %d %s %s" % (node, x(0.0), x(rng.choice([0.0, 12.0]))))
                self.lines.append("p_scroll %d" % rng.choice(self.children.get(node, [node]) or [node]))

    def drag(self):
        if rng.random() < 0.7:
            self.now += rng.choice([300, 500])
            self.lines.append("p_tick %d" % self.now)
            self.lines.append("p_settle")
        grips = [self.grip[m] for m in self.modals if m in self.grip]
        base = rng.choice(grips) if grips and rng.random() < 0.85 else rng.choice([60.0, 150.0])
        y = base + rng.choice([0.0, 2.0, 10.0, 47.5, 60.0])
        x0 = rng.choice([10.0, 200.0, 390.0])
        self.lines.append("p_pointer 0 %d %s %s" % (rng.choice([0, 0, 0, 1]), x(x0), x(y)))
        for _ in range(rng.randint(0, 7)):
            self.now += rng.choice([0, 8, 16, 16])
            y += rng.choice([1.0, 3.0, 20.0, 60.0, 90.0, -30.0, -2.0])
            self.lines.append("p_env %d %d %d %d %s %s" % (self.now, self.reduced, self.dark, self.boxes,
                                                           x(400.0), x(300.0)))
            self.lines.append("p_pointer 2 0 %s %s" % (x(x0), x(y)))
        self.lines.append("p_pointer %d 0 %s %s" % (rng.choice([1, 1, 3]), x(x0), x(y)))
        self.lines.append("p_settle")
        for _ in range(rng.randint(0, 3)):
            self.tick()
            self.lines.append("p_settle")

    def relayout(self):
        candidates = self.navs + self.tabs + self.modals
        if not candidates:
            return
        node = rng.choice(candidates)
        self.layout(node, self.area())
        for child in self.children.get(node, [])[:2]:
            if rng.random() < 0.5:
                self.layout(child, self.area())
        self.commit()

    def environment(self):
        self.reduced = 1 if rng.random() < 0.15 else 0
        self.dark = 1 if rng.random() < 0.3 else 0
        self.boxes = rng.choice([0, 1, 1, 2])
        self.lines.append("p_env %d %d %d %d %s %s" % (self.now, self.reduced, self.dark, self.boxes,
                                                       x(400.0), x(300.0)))

    def header_props(self):
        if not self.navs:
            return
        host = rng.choice(self.navs)
        name = rng.choice(["NavigationHeaderShown", "NavigationTitle", "NavigationHeaderSearchEnabled",
                           "NavigationHeaderTransparent", "NavigationHeaderTintColor", "NavigationGestureEnabled",
                           "NavigationHeaderSearchPlaceholder"])
        value = {"NavigationTitle": lambda: S(rng.choice(WORDS)),
                 "NavigationHeaderSearchPlaceholder": lambda: rng.choice([S("Find"), "N"]),
                 "NavigationHeaderTintColor": lambda: I(color())}.get(name, lambda: B(rng.random() < 0.6))()
        self.update(host, name, value)
        self.commit()

    def remove_something(self):
        candidates = [n for n in self.parent if n != 1]
        if candidates:
            self.remove(rng.choice(candidates))
            self.commit()

    def op(self):
        r = rng.random()
        if r < 0.2:
            self.navigate()
        elif r < 0.27:
            self.release()
        elif r < 0.5:
            self.tick()
        elif r < 0.6:
            self.touch_tabs()
        elif r < 0.75:
            self.touch_modal()
        elif r < 0.8:
            self.relayout()
        elif r < 0.84:
            self.environment()
        elif r < 0.88:
            self.header_props()
        elif r < 0.9:
            self.remove_something()
        elif r < 0.95:
            self.lines.append("flush 1")
        elif r < 0.97:
            self.lines.append("p_state")
        else:
            self.lines.append("query")

    def script(self):
        self.lines.append("scene")
        self.lines.append("p_locale %s" % S(rng.choice(["en", "pt-BR", "es_ES.UTF-8", "fr"])))
        self.environment()
        self.tree()
        self.lines.append("flush 1")
        self.lines.append("query")
        self.lines.append("p_state")
        for _ in range(rng.randint(10, 60)):
            self.op()
        for _ in range(3):
            self.now += 400
            self.lines.append("p_tick %d" % self.now)
            self.lines.append("p_settle")
        self.lines.append("flush 1")
        self.lines.append("query")
        self.lines.append("p_state")
        self.lines.append("endscene")
        return self.lines


def main():
    out = sys.stdout
    for _ in range(COUNT):
        for line in Gen().script():
            out.write(line + "\n")


main()
