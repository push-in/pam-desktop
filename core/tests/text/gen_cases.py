#!/usr/bin/env python3
"""Writes the seeded stage 5e parity cases that the C driver (driver.c) and
the Rust recorder (recorder/) both replay.

Usage: python3 gen_cases.py <pd_keys.h> <seed> <count> > cases.txt

Format: blocks `case NAME` ... `end`; one operation per line, tokens
separated by spaces. Text is UTF-8 hex (`-` is empty), f32 the hex of its
bits. Both replayers print `case NAME`, one line per output, `end`.

  Formats (no scene):  ff SPEC TEXT            Format::format
                       fp SPEC TEXT            Format::value_for_php
                       fe SPEC PREV NEW CARET  Format::edit -> text caret
                       loc                     system_locale()
    SPEC: N | P PATTERN SLOT | C PREFIX SUFFIX DECIMALS LOCALE
          | D PREFIX SUFFIX MIN MAX LOCALE
  Scene:  apply N + N lines `m create|remove|update|move|layout|root ...`
          (values N, S:hex, I:int, F:f64hex, B:0|1, Y:hex), commit (changes to
          Inputs/TextSelection/TextLayouts, after_commit, retry_autofocus as
          runtime.rs), now MS, scale F32
  Inputs: edit ID TEXT START END, selchange ID S E, key ID TEXT, submit ID,
          csize ID W H, focus ID 0|1, tick, flush, settext ID TEXT,
          qinput ID, pend ID, retry
  Selection: starget ID, sbegin ID INDEX CLICKS EXTEND, sextend INDEX, send,
          sall, sclear, squery
  TextLayouts: tleval (fake measurer), tllistens ID, tldown ID INDEX,
          tlup HAS ID INDEX, tlpressing
  After every operation that can produce output, the drained events
  (`E node kind payload`), host commands (`C ...`) and the next timer
  deadline (`T at|N`) are printed.
"""
import random
import re
import struct
import sys

KEYS_HEADER, SEED, COUNT = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
rng = random.Random(SEED)

KEY = {name: int(value) for name, value in
       re.findall(r"X\((\w+), (\d+)\)", open(KEYS_HEADER, encoding="utf-8").read().split("PD_KEY_NAMES")[1])}

KIND_TEXT, KIND_BUTTON, KIND_INPUT, KIND_VIEW, KIND_PRESSABLE = 4, 5, 6, 11, 12


def hx(text):
    data = text.encode("utf-8")
    return data.hex() if data else "-"


def f32(value):
    return struct.pack(">f", value).hex()


def f64(value):
    return struct.pack(">d", value).hex()


# ---- random text ---------------------------------------------------------------------

PIECES = (
    list("0123456789") * 4
    + list(".,-+ '()#/:_")
    + [" ", " ", "\t", "　"]          # whitespace and the French group separator
    + list("abcXYZ") + ["é", "ß", "Ω", "ı"]
    + ["é", "́", "̈", "ñ"]     # combining marks
    + ["😀", "👍🏽", "🇧🇷", "👨‍👩‍👧", "‍", "️"]  # emoji, ZWJ sequences
    + ["٣", "３", "Ⅻ", "½", "²"]                    # numeric but not ASCII digits
    + ["R$", "$", "€", "kg", " cm", "USD"]
)


def rand_text(maximum=14):
    return "".join(rng.choice(PIECES) for _ in range(rng.randint(0, maximum)))


def digits_text(maximum=14):
    return "".join(rng.choice("0123456789") for _ in range(rng.randint(0, maximum)))


def number_text():
    sign = rng.choice(["", "", "-", "+", " -"])
    whole = digits_text(8)
    if rng.random() < 0.3:
        groups = []
        while whole:
            groups.insert(0, whole[-3:])
            whole = whole[:-3]
        whole = rng.choice([",", ".", " ", "'"]).join(groups)
    frac = ""
    if rng.random() < 0.6:
        frac = rng.choice([".", ","]) + digits_text(5)
    if rng.random() < 0.1:
        frac += rng.choice([".", ","]) + digits_text(2)
    return sign + whole + frac


def value_text():
    r = rng.random()
    if r < 0.35:
        return digits_text()
    if r < 0.65:
        return number_text()
    return rand_text()


def mutate(text):
    chars = list(text)
    r = rng.random()
    if r < 0.45 or not chars:
        position = rng.randint(0, len(chars))
        chars[position:position] = list(rng.choice(PIECES))
        caret = position + 1
    elif r < 0.85:
        position = rng.randrange(len(chars))
        del chars[position]
        caret = position
    else:
        position = rng.randint(0, len(chars))
        chars[position:position] = list(digits_text(3))
        caret = position
    if rng.random() < 0.15:
        caret = rng.randint(0, len(chars) + 3)
    return "".join(chars), caret


def utf16_len(text):
    return len(text.encode("utf-16-le")) // 2


# ---- formats -------------------------------------------------------------------------

PATTERNS = ["(##) #####-####", "###.###.###-##", "##/##/####", "#####-###", "99:99", "XX-XX",
            "(###) ###-####", "", "#", "+## (##) ####", "№ ###", "😀##😀##", "é##", "##.##,##"]
LOCALES = ["", "pt-BR", "en-US", "fr-FR", "de", "ch", "sv_SE.UTF-8", "xx", "PT", "nb-NO", "de-CH",
           "verylonglanguage", "tr", "es_ES", "ru.KOI8", "-", "C"]
PREFIXES = ["", "R$ ", "$", "€", "US$ ", "¥", "-", " ", "😀"]
SUFFIXES = ["", " USD", " €", " kr", " kg", " cm", "%", "0", ".", ","]


def rand_format():
    kind = rng.choice("NPPCCDDD")
    if kind == "N":
        return "N"
    if kind == "P":
        pattern = rng.choice(PATTERNS) if rng.random() < 0.7 else rand_text(10)
        slot = rng.choice(["#", "#", "9", "X", "0", "😀", "é"])
        return "P %s %d" % (hx(pattern), ord(slot))
    if kind == "C":
        return "C %s %s %d %s" % (hx(rng.choice(PREFIXES)), hx(rng.choice(SUFFIXES)), rng.randint(0, 6),
                                  hx(rng.choice(LOCALES)))
    maximum = rng.randint(0, 6)
    return "D %s %s %d %d %s" % (hx(rng.choice(PREFIXES)), hx(rng.choice(SUFFIXES)), rng.randint(0, maximum), maximum,
                                 hx(rng.choice(LOCALES)))


def format_case(index):
    lines = ["case format%d" % index]
    for _ in range(rng.randint(1, 4)):
        spec = rand_format()
        for _ in range(rng.randint(3, 12)):
            r = rng.random()
            if r < 0.35:
                lines.append("ff %s %s" % (spec, hx(value_text())))
            elif r < 0.55:
                lines.append("fp %s %s" % (spec, hx(value_text())))
            else:
                previous = value_text()
                proposed, caret = mutate(previous)
                lines.append("fe %s %s %s %d" % (spec, hx(previous), hx(proposed), caret))
    lines.append("end")
    return lines


# ---- scenes --------------------------------------------------------------------------

def S(text):
    return "S:" + (text.encode("utf-8").hex())


def I(value):
    return "I:%d" % value


def F(value):
    return "F:" + f64(value)


def B(value):
    return "B:%d" % (1 if value else 0)


def color():
    return I(rng.choice([0xFF000000, 0xFFE7EFF5, 0x80FF0000, 0, 0x12345678, -1, 0x1FFFFFFFF]))


def props_line(props):
    return "%d %s" % (len(props), " ".join("%d %s" % (KEY[k], v) for k, v in props))


HANDLERS = ["OnChange", "OnSubmit", "OnFocus", "OnBlur", "OnInputEndEditing", "OnInputSelectionChange",
            "OnInputKeyPress", "OnInputContentSizeChange"]


def input_props():
    props = []
    p = rng.random

    def add(name, value):
        props.append((name, value))

    if p() < 0.8:
        add(rng.choice(["Value", "Value", "Text"]), S(value_text()))
    fmt = rng.choice([1, 1, 2, 2, 3, 3, 4, 4, 0, 5, None])
    if fmt is not None:
        add("InputFormat", I(fmt))
    if p() < 0.6:
        add("InputFormatPattern", S(rng.choice(PATTERNS) if p() < 0.8 else rand_text(140)))
    if p() < 0.4:
        add("InputFormatPlaceholder", S(rng.choice(["#", "9", "", "X", "😀", "ab"])))
    if p() < 0.5:
        add("InputFormatPrefix", S(rng.choice(PREFIXES) if p() < 0.9 else rand_text(20)))
    if p() < 0.5:
        add("InputFormatSuffix", S(rng.choice(SUFFIXES)))
    if p() < 0.5:
        add("InputFormatDecimalDigits", I(rng.randint(-2, 9)))
    if p() < 0.4:
        add("InputFormatDecimalMinDigits", I(rng.randint(-2, 9)))
    if p() < 0.6:
        add("InputFormatLocale", S(rng.choice(LOCALES)))
    if p() < 0.7:
        add("InputSyncMode", I(rng.randint(0, 6)))
    if p() < 0.5:
        add("InputDebounceMs", I(rng.choice([0, 0, 10, 48, 100, 5000, 9000, -5])))
    if p() < 0.4:
        add("InputSubmitBehavior", I(rng.randint(1, 3)))
    if p() < 0.3:
        add("Multiline", B(p() < 0.5))
    if p() < 0.25:
        add("AutoFocus", B(p() < 0.7))
    if p() < 0.15:
        add("Visible", B(p() < 0.4))
    if p() < 0.3:
        add("InputSelectionStart", I(rng.choice([0, 1, 3, 7, 50, -4, 4294967301])))
    if p() < 0.3:
        add("InputSelectionEnd", I(rng.choice([0, 2, 5, 9, 60, -1])))
    for handler in HANDLERS:
        if p() < 0.6:
            add(handler, B(True))
    # InputConfig
    if p() < 0.3:
        add("Placeholder", S(rand_text(8)))
    if p() < 0.2:
        add("PlaceholderColor", color())
    if p() < 0.3:
        add("FontFamily", S(rng.choice(["Inter", "", "Fira Code, monospace"])))
    if p() < 0.4:
        add("FontSize", F(rng.choice([0.5, 12.0, 14.0, 17.5, 0.0, -3.0, 1e30])))
    if p() < 0.3:
        add("FontWeight", I(rng.choice([0, 100, 400, 700, 1200])))
    if p() < 0.2:
        add("FontStyle", I(rng.choice([1, 2, 3])))
    if p() < 0.2:
        add("FontFeatureSettings", S('"tnum"'))
    if p() < 0.3:
        add("TextColor", color())
    if p() < 0.3:
        add("TextAlign", I(rng.randint(0, 4)))
    if p() < 0.3:
        add("InputTextAlignVertical", I(rng.randint(0, 5)))
    for name in ("PaddingLeft", "PaddingTop", "PaddingRight", "PaddingBottom", "Padding", "BorderWidth",
                 "BorderLeftWidth", "BorderTopWidth"):
        if p() < 0.2:
            add(name, F(rng.choice([0.0, 1.0, 2.5, 16.0, 12.0])))
    if p() < 0.2:
        add("LetterSpacing", F(rng.choice([0.0, 0.5, -1.0])))
    if p() < 0.3:
        add("LineHeight", F(rng.choice([0.0, 18.0, 20.5, -2.0])))
    if p() < 0.2:
        add("FontSmoothing", S(rng.choice(["antialiased", "auto"])))
    if p() < 0.2:
        add("Secure", B(p() < 0.6))
    if p() < 0.2:
        add("InputEditable", B(p() < 0.5))
    if p() < 0.2:
        add("Enabled", B(p() < 0.5))
    if p() < 0.3:
        add("MaxLength", I(rng.choice([0, 5, 140, -1, 1 << 40])))
    if p() < 0.3:
        add("InputMode", I(rng.randint(0, 9)))
    if p() < 0.3:
        add("KeyboardType", I(rng.randint(0, 7)))
    if p() < 0.3:
        add("InputAutoCapitalize", I(rng.randint(0, 5)))
    if p() < 0.2:
        add("InputAutoCorrect", B(p() < 0.5))
    if p() < 0.2:
        add("SelectionColor", color())
    if p() < 0.2:
        add("InputCursorColor", color())
    for name in ("InputCaretHidden", "InputContextMenuHidden", "InputSelectTextOnFocus"):
        if p() < 0.15:
            add(name, B(p() < 0.5))
    if p() < 0.15:
        add("TextAllowFontScaling", B(p() < 0.5))
    if p() < 0.15:
        add("TextMaxFontSizeMultiplier", F(rng.choice([0.5, 1.0, 1.5])))
    rng.shuffle(props)
    # keys must be unique and sorted for the engine's node invariant
    unique = {}
    for name, value in props:
        unique[name] = value
    return sorted(unique.items(), key=lambda item: KEY[item[0]])


def spans_for(text):
    n = len(text)
    if n == 0:
        return ""
    records = []
    for _ in range(rng.randint(1, 4)):
        start = rng.randint(0, n)
        end = rng.randint(start, n + 2)
        press = rng.choice(["", "", "0", "1", "7", "-1", "x"])
        size = rng.choice(["", "", "18", "0", "nan"])
        records.append("%d,%d,%s,,,,,,,,%s," % (start, end, size, press))
    return ";".join(records)


def text_props(selectable_bias=0.6):
    props = {}
    text = rand_text(24)
    props["Text"] = S(text)
    if rng.random() < selectable_bias:
        props["TextSelectable"] = B(rng.random() < 0.85)
    if rng.random() < 0.5:
        props["TextSpans"] = S(spans_for(text))
    if rng.random() < 0.6:
        props["OnTextLayout"] = B(True)
    if rng.random() < 0.5:
        props["OnSpanPress"] = B(True)
    if rng.random() < 0.4:
        props["NumberOfLines"] = I(rng.choice([0, 1, 2, 3]))
    if rng.random() < 0.3:
        props["FontSize"] = F(rng.choice([10.0, 14.0, 22.0]))
    if rng.random() < 0.2:
        props["LineHeight"] = F(rng.choice([0.0, 18.0, 30.0]))
    if rng.random() < 0.2:
        props["LetterSpacing"] = F(rng.choice([0.0, 1.0]))
    if rng.random() < 0.3:
        props["Padding"] = F(rng.choice([0.0, 4.0, 40.0]))
    if rng.random() < 0.1:
        props["WindowDrag"] = B(True)
    return sorted(props.items(), key=lambda item: KEY[item[0]])


def layout(node, width=None):
    width = rng.choice([0.0, 40.0, 120.0, 300.0, 33.3, -5.0]) if width is None else width
    return "m layout %d %s %s %s %s" % (node, f32(rng.choice([0.0, 10.0])), f32(rng.choice([0.0, 25.0])), f32(width),
                                        f32(rng.choice([20.0, 44.0])))


class Script:
    def __init__(self, index):
        self.lines = ["case scene%d" % index]
        self.next_id = 2
        self.inputs = []      # ids
        self.texts = {}       # id -> plain text (approximate, for offsets)
        self.containers = [1]
        self.typed = {}       # id -> strings typed (for echoes)
        self.current = {}     # id -> text the generator thinks the control shows
        self.now = 1000

    def apply(self, mutations):
        self.lines.append("apply %d" % len(mutations))
        self.lines.extend(mutations)

    def new_id(self):
        node = self.next_id
        self.next_id += 1
        return node

    def create_input(self, parent):
        node = self.new_id()
        props = input_props()
        value = next((v for k, v in props if k in ("Value", "Text")), None)
        self.inputs.append(node)
        self.typed[node] = []
        self.current[node] = bytes.fromhex(value[2:]).decode() if value else ""
        return ["m create %d %d %d %d %s" % (node, parent, rng.randint(0, 5), KIND_INPUT, props_line(props)),
                layout(node, 200.0)]

    def create_text(self, parent):
        node = self.new_id()
        props = text_props()
        self.texts[node] = bytes.fromhex(dict(props)["Text"][2:]).decode()
        kind = KIND_TEXT if rng.random() < 0.9 else KIND_BUTTON
        return ["m create %d %d %d %d %s" % (node, parent, rng.randint(0, 5), kind, props_line(props)), layout(node)]

    def create_container(self, parent):
        node = self.new_id()
        r = rng.random()
        if r < 0.3:
            kind, props = KIND_PRESSABLE, []
        elif r < 0.45:
            kind, props = KIND_VIEW, [("OnPress", B(True))]
        elif r < 0.55:
            kind, props = KIND_VIEW, [("WindowDrag", B(True))]
        elif r < 0.65:
            kind, props = KIND_VIEW, [("Visible", B(False))]
        else:
            kind, props = KIND_VIEW, []
        props.sort(key=lambda item: KEY[item[0]])
        self.containers.append(node)
        return ["m create %d %d %d %d %s" % (node, parent, rng.randint(0, 5), kind, props_line(props)),
                layout(node, 400.0)]

    def build(self):
        batch = ["m create 1 0 0 %d 0" % KIND_VIEW, "m root 1", layout(1, 800.0)]
        for _ in range(rng.randint(0, 3)):
            batch += self.create_container(rng.choice(self.containers))
        for _ in range(rng.randint(1, 4)):
            batch += self.create_input(rng.choice(self.containers))
        for _ in range(rng.randint(1, 4)):
            batch += self.create_text(rng.choice(self.containers))
        self.apply(batch)
        self.lines.append("commit")

    def pick_input(self):
        if self.inputs and rng.random() < 0.92:
            return rng.choice(self.inputs)
        return rng.choice([1, 999, self.next_id - 1])

    def pick_text(self):
        if self.texts and rng.random() < 0.9:
            return rng.choice(list(self.texts))
        return rng.choice([1, 999] + self.inputs[:1])

    def step(self):
        r = rng.random()
        L = self.lines
        if r < 0.20:
            node = self.pick_input()
            text, caret = mutate(self.current.get(node, ""))
            if rng.random() < 0.15:
                text = value_text()
                caret = len(text)
            self.typed.setdefault(node, []).append(text)
            self.current[node] = text
            pre = text[:caret]
            offset = utf16_len(pre) if rng.random() < 0.9 else rng.randint(0, utf16_len(text) + 3)
            L.append("edit %d %s %d %d" % (node, hx(text), offset, offset))
        elif r < 0.27:
            L.append("focus %d %d" % (self.pick_input(), rng.random() < 0.6))
        elif r < 0.33:
            self.now += rng.choice([1, 10, 47, 48, 49, 100, 2999, 3001, 6000])
            L.append("now %d" % self.now)
            if rng.random() < 0.8:
                L.append("tick")
        elif r < 0.36:
            L.append("submit %d" % self.pick_input())
        elif r < 0.38:
            L.append("selchange %d %d %d" % (self.pick_input(), rng.randint(0, 9), rng.randint(0, 9)))
        elif r < 0.40:
            L.append("key %d %s" % (self.pick_input(), hx(rng.choice(["Enter", "Backspace", "a", "😀" * 70,
                                                                      "x" * 80]))))
        elif r < 0.42:
            L.append("csize %d %s %s" % (self.pick_input(), f32(rng.choice([0.0, 120.5, 1e9])),
                                         f32(rng.choice([18.0, 300.25]))))
        elif r < 0.45:
            L.append("flush")
        elif r < 0.47:
            node = self.pick_input()
            text = rng.choice(["", value_text()])
            self.current[node] = text
            L.append("settext %d %s" % (node, hx(text)))
        elif r < 0.50:
            L.append("qinput %d" % self.pick_input())
            L.append("pend %d" % self.pick_input())
        elif r < 0.60:
            # PHP sends a value back: an echo of something typed, or a new value.
            node = self.pick_input()
            typed = self.typed.get(node) or [""]
            value = rng.choice(typed) if rng.random() < 0.6 else value_text()
            key = KEY["Value"] if rng.random() < 0.85 else KEY["Text"]
            muts = ["m update %d %d %s" % (node, key, S(value) if rng.random() < 0.95 else "N")]
            if rng.random() < 0.2:
                name, values = rng.choice([
                    ("InputFormat", [I(1), I(2), I(3), I(4)]),
                    ("InputFormatLocale", [S("pt-BR"), S("en-US"), S("")]),
                    ("InputSelectionStart", [I(0), I(2), I(99)]),
                    ("InputSelectionEnd", [I(1), I(4), "N"]),
                    ("AutoFocus", [B(True), B(False)]),
                    ("Visible", [B(True), B(False)]),
                    ("Placeholder", [S("Nome"), "N"]),
                    ("FontSize", [F(16.0), F(14.0)]),
                    ("InputSyncMode", [I(1), I(3), I(4), I(5)]),
                    ("OnChange", [B(True), "N"]),
                ])
                muts.append("m update %d %d %s" % (node, KEY[name], rng.choice(values)))
            self.apply(muts)
            L.append("commit")
        elif r < 0.63:
            batch = []
            if rng.random() < 0.5:
                batch += self.create_input(rng.choice(self.containers))
            else:
                batch += self.create_text(rng.choice(self.containers))
            self.apply(batch)
            L.append("commit")
        elif r < 0.65:
            pool = self.inputs + list(self.texts)
            if pool:
                node = rng.choice(pool)
                self.apply(["m remove %d" % node])
                if node in self.inputs:
                    self.inputs.remove(node)
                self.texts.pop(node, None)
                L.append("commit")
        elif r < 0.67:
            L.append("scale %s" % f32(rng.choice([1.0, 1.5, 0.0, 2.0])))
            L.append("retry")
        elif r < 0.70:
            node = self.pick_text()
            L.append("starget %d" % node)
        elif r < 0.78:
            node = self.pick_text()
            length = utf16_len(self.texts.get(node, ""))
            L.append("sbegin %d %d %d %d" % (node, rng.randint(0, length + 2), rng.choice([0, 1, 1, 2, 2, 3, 4]),
                                           rng.random() < 0.2))
        elif r < 0.83:
            L.append("sextend %d" % rng.randint(0, 30))
        elif r < 0.85:
            L.append(rng.choice(["send", "sall", "sclear"]))
        elif r < 0.87:
            L.append("squery")
        elif r < 0.90:
            node = self.pick_text()
            muts = []
            choice = rng.random()
            if choice < 0.4:
                text = rand_text(24)
                self.texts[node] = text
                muts.append("m update %d %d %s" % (node, KEY["Text"], S(text)))
            elif choice < 0.6:
                muts.append("m update %d %d %s" % (node, KEY["TextSelectable"], B(rng.random() < 0.5)))
            elif choice < 0.8:
                muts.append(layout(node))
            else:
                muts.append("m update %d %d %s" % (node, KEY["OnTextLayout"], rng.choice([B(True), "N"])))
            self.apply(muts)
            L.append("commit")
        elif r < 0.94:
            L.append("tleval")
        elif r < 0.95:
            L.append("tllistens %d" % self.pick_text())
        elif r < 0.98:
            node = self.pick_text()
            length = utf16_len(self.texts.get(node, ""))
            L.append("tldown %d %d" % (node, rng.randint(0, length + 1)))
            node2 = node if rng.random() < 0.8 else self.pick_text()
            L.append("tlup %d %d %d" % (rng.random() < 0.9, node2, rng.randint(0, length + 1)))
        else:
            L.append("tlpressing")

    def finish(self):
        self.lines.append("end")
        return self.lines


def scene_case(index):
    script = Script(index)
    script.build()
    for _ in range(rng.randint(20, 90)):
        script.step()
    return script.finish()


def directed_cases():
    """Long typing sessions: the in-flight echo queue (limit 64, 3000 ms window)."""
    cases = []
    for sync, focused in ((3, True), (2, True), (1, False), (3, False)):
        name = "echo_sync%d_focus%d" % (sync, focused)
        props = sorted([("Value", S("")), ("InputSyncMode", I(sync)), ("InputDebounceMs", I(0)),
                        ("OnChange", B(True)), ("OnBlur", B(True)), ("OnInputEndEditing", B(True))],
                       key=lambda item: KEY[item[0]])
        lines = ["case " + name, "apply 4", "m create 1 0 0 %d 0" % KIND_VIEW, "m root 1",
                 "m create 2 1 0 %d %s" % (KIND_INPUT, props_line(props)), layout(2, 200.0), "commit"]
        if focused:
            lines.append("focus 2 1")
        typed = []
        now = 1000
        for n in range(1, 90):
            text = "".join(str(d % 10) for d in range(n))
            typed.append(text)
            now += 30
            lines += ["now %d" % now, "edit 2 %s %d %d" % (hx(text), n, n)]
            if n % 7 == 0:
                lines.append("tick")
        for index in (0, 10, 30, 70, 88, 5):
            now += 500 if index != 5 else 3500
            lines += ["now %d" % now, "apply 1", "m update 2 %d %s" % (KEY["Value"], S(typed[index])), "commit",
                      "qinput 2"]
        lines += ["focus 2 0", "qinput 2", "end"]
        cases.append(lines)
    return cases


out = ["case locale", "loc", "end"]
for case in directed_cases():
    out += case
for i in range(COUNT):
    out += format_case(i)
    out += scene_case(i)
sys.stdout.write("\n".join(out) + "\n")
