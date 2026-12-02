#!/usr/bin/env python3
"""Writes the seeded parity cases that the C driver and the Rust recorder
both replay (see README in this directory for the format).

Usage: python3 gen_cases.py <pd_keys.h> <seed> <count> > cases.txt
"""
import math
import random
import re
import struct
import sys

KEYS_HEADER, SEED, COUNT = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
rng = random.Random(SEED)

KEY = {}
for name, value in re.findall(r"X\((\w+), (\d+)\)", open(KEYS_HEADER, encoding="utf-8").read().split("PD_KEY_NAMES")[1]):
    KEY[name] = int(value)
ALL_KEYS = sorted(KEY.values())

RELEVANT = """AccessibilityActions AccessibilityBusy AccessibilityCheckedState AccessibilityExpanded AccessibilityHint
AccessibilityImportance AccessibilityLabel AccessibilityLiveRegion AccessibilityRole AccessibilitySelected
AccessibilityValueMax AccessibilityValueMin AccessibilityValueNow AccessibilityValueText Accessible AlignItems AlignSelf
BackdropBlurRadius BackdropColorMatrix BackgroundColor BackgroundGradient BlurRadius BorderBottomColor
BorderBottomLeftRadius BorderBottomRightRadius BorderBottomWidth BorderCollapse BorderColor BorderGradient
BorderLeftColor BorderLeftWidth BorderRadius BorderRightColor BorderRightWidth BorderStyle BorderTopColor
BorderTopLeftRadius BorderTopRightRadius BorderTopWidth BorderWidth BoxShadows CaptureKeys Checked Cursor Elevation
Enabled FilterColorMatrix FlexDirection FlexGrow FontFamily FontFeatureSettings FontSize FontSmoothing FontStyle
FontWeight InlineLevel JustifyContent LetterSpacing LineHeight ListHorizontal Loading MinWidth Multiline NativeRef
NumberOfLines OnAccessibilityAction OnDoubleTap OnKeyDown OnLongPress OnPress OnPressIn OnPressOut Opacity Overflow
Padding PaddingBottom PaddingHorizontal PaddingLeft PaddingRight PaddingTop PaddingVertical PointerEvents Rotation
ScaleX ScaleY ScrollbarColor ScrollbarGutter ScrollbarThickness ScrollbarTrackColor ScrollbarWidth ScrollBothAxes
ScrollEnabled ScrollHorizontal Selected ShadowBlurRadius ShadowColor ShadowOffsetX ShadowOffsetY ShadowSpreadRadius
ShowsScrollIndicator TableDisplay TestId Text TextAlign TextAllowFontScaling TextBreakStrategy TextColor TextDecoration
TextEllipsizeMode TextHyphenationFrequency TextMaxFontSizeMultiplier TextSelectable TextShadowColor TextShadowOffsetX
TextShadowOffsetY TextShadowRadius TextSpanBoxes TextSpans TextTransform Tooltip TransformOriginX TransformOriginY
TranslationX TranslationXPercent TranslationY TranslationYPercent Value Visible Width ZIndex""".split()
RELEVANT = [name for name in RELEVANT if name in KEY]

COLOR_KEYS = {n for n in RELEVANT if n.endswith("Color")}
STRUCTURED = {"TextSpans", "TextSpanBoxes", "BoxShadows", "BackgroundGradient", "BorderGradient", "FilterColorMatrix",
              "BackdropColorMatrix", "AccessibilityActions", "Cursor", "FontSmoothing", "NativeRef", "CaptureKeys",
              "Text", "FontFamily", "FontFeatureSettings", "Tooltip", "AccessibilityLabel", "AccessibilityHint",
              "TestId", "AccessibilityValueText"}

WORDS = ["Olá", "ação", "já", "feita", "R$ 1,00", "ΣΑΣ", "ὈΔΥΣΣΕΎΣ", "straße", "İstanbul", "ǅemal", "ﬁne", "😀x",
         "日本語", "e\u0301", "a\tb", "Ctrl+Enter", "mundo-novo", "x", "", " ", "ŉ", "ΐ", "ǰ", "Σ", "aΣ b", "AΣ.",
         "\u0130", "ꭰ", "ⓐ", "Ⅻ", "ß", "\u1e9e", "12,5%", "a_b", "ünïcödé"]


def f32_bits(value):
    return struct.unpack("<I", struct.pack("<f", value))[0]


def f32_bits_to_float(bits):
    return struct.unpack("<f", struct.pack("<I", bits))[0]


def x32(value):
    return "x%08x" % f32_bits(value)


def x32_raw(bits):
    return "x%08x" % bits


def f64hex(value):
    return "%016x" % struct.unpack("<Q", struct.pack("<d", value))[0]


def S(text):
    return "S:" + text.encode("utf-8").hex()


def Y(data):
    return "Y:" + bytes(data).hex()


def rand_text():
    n = rng.choice([0, 1, 1, 2, 3])
    return " ".join(rng.choice(WORDS) for _ in range(n))


def rand_float(kind="any"):
    r = rng.random()
    if r < 0.03:
        return rng.choice([float("nan"), float("inf"), -float("inf"), -0.0])
    if kind == "small":
        return rng.choice([0.0, 0.5, 1.0, 2.0, rng.uniform(-3, 3)])
    if r < 0.4:
        return float(rng.randint(-20, 400))
    if r < 0.8:
        return round(rng.uniform(-50, 500), rng.choice([1, 2, 3, 6]))
    return rng.uniform(-1e4, 1e4)


def rand_color_int():
    r = rng.random()
    if r < 0.5:
        return rng.randint(0, 0xFFFFFFFF)
    if r < 0.8:
        return rng.randint(-(2 ** 31), -1)
    return rng.choice([0, -1, 0xFF000000, 0xFFFFFFFF, 0x80FF7F00, 0x00FFFFFF, 2 ** 40 + 5])


def num_token(value):
    return "%r" % value if rng.random() < 0.5 else str(int(value)) if value == value and abs(value) < 1e9 and value == int(value) else repr(value)


def json_number(value):
    if value != value or value in (float("inf"), -float("inf")):
        return "0"
    if rng.random() < 0.5 and abs(value) < 1e9:
        return str(int(value))
    return repr(value)


def rand_spans(text_len):
    records = []
    for _ in range(rng.randint(0, 4)):
        start = rng.randint(0, text_len + 2)
        end = rng.randint(0, text_len + 3)
        fields = [str(start), str(end)]
        fields.append(rng.choice(["", "", "18", "0", "-2", "12.5", "nan", "inf"]))
        fields.append(rng.choice(["", "700", "100", "0", "2000", "x"]))
        fields.append(rng.choice(["", "1", "2"]))
        fields.append(rng.choice(["", "-65536", "4278190080", "16777215"]))
        fields.append(rng.choice(["", "-16777216"]))
        fields.append(rng.choice(["", "1", "2", "3", "4"]))
        fields.append(rng.choice(["", "1.5", "-0.5", "inf"]))
        fields.append(rng.choice(["", "ui-monospace|Liberation Mono", "Inter"]))
        fields.append(rng.choice(["", "3", "-1", "0"]))
        fields.append(rng.choice(["", "1", "2", "3", "4"]))
        records.append(",".join(fields[: rng.randint(2, 12)]))
    return ";".join(records) + rng.choice(["", "", ";"])


def rand_boxes(text_len):
    records = []
    for _ in range(rng.randint(0, 3)):
        fields = [str(rng.randint(0, text_len + 1)), str(rng.randint(0, text_len + 2))]
        for _ in range(12):
            fields.append(rng.choice(["", "1", "6", "2.5", "-3", "2000", "-1", "-16777216", "15.4", "nan"]))
        fields.append(rng.choice(["", "1", "0"]))
        records.append(",".join(fields[: rng.randint(2, 15)]))
    return ";".join(records)


def rand_stop():
    fields = [str(rand_color_int())]
    if rng.random() < 0.8:
        fields.append(json_number(rng.choice([0, 0.25, 0.5, 1, 30, 100, -0.2, 1.4])))
    if rng.random() < 0.8:
        fields.append(str(rng.choice([0, 1, 2])))
    return "[" + ",".join(fields) + "]"


def rand_gradients():
    if rng.random() < 0.1:
        return rng.choice(["", "[", "{}", "[1,2]", "[{\"s\":[]}]", "null"])
    layers = []
    for _ in range(rng.randint(1, 3)):
        parts = ['"s":[' + ",".join(rand_stop() for _ in range(rng.randint(1, 5))) + "]"]
        t = rng.choice([1, 2, 3, None, 7])
        if t is not None:
            parts.append('"t":%d' % t)
        if rng.random() < 0.6:
            parts.append('"m":%d' % rng.choice([1, 2, 3]))
        if rng.random() < 0.6:
            parts.append('"a":%s' % json_number(rng.choice([0, 90, 180, 45.5, -30, 400])))
        if rng.random() < 0.4:
            parts.append('"x":%d,"y":%d' % (rng.choice([-1, 0, 1]), rng.choice([-1, 0, 1])))
        if rng.random() < 0.4:
            parts.append('"p":[%s]' % ",".join(json_number(rng.uniform(-0.5, 1.5)) for _ in range(rng.randint(0, 4))))
        if rng.random() < 0.5:
            parts.append('"c":[[%s,%d],[%s,%d]]' % (json_number(rng.choice([0, 0.2, 50, 1])), rng.choice([1, 2]),
                                                    json_number(rng.choice([0, 1, 30])), rng.choice([1, 2])))
        if rng.random() < 0.5:
            parts.append('"e":%d' % rng.choice([0, 1]))
        if rng.random() < 0.6:
            parts.append('"z":%d' % rng.choice([1, 2, 3, 4, 5, 9]))
        if rng.random() < 0.3:
            parts.append('"w":[%s,%d],"h":[%s,%d]' % (json_number(rng.choice([40, 0.5, 10])), rng.choice([1, 2]),
                                                     json_number(rng.choice([0.5, 20])), rng.choice([1, 2])))
        if rng.random() < 0.3:
            parts.append('"r":%d' % rng.choice([0, 1]))
        rng.shuffle(parts)
        layers.append("{" + ",".join(parts) + "}")
    return "[" + ",".join(layers) + "]"


def rand_shadows():
    if rng.random() < 0.1:
        return rng.choice(["", "[", "[[1,2]]", "{}", "[[0,0,0,0,\"x\"]]"])
    items = []
    for _ in range(rng.randint(0, 3)):
        fields = [json_number(rand_float("small") * 10) for _ in range(4)]
        fields.append(rng.choice([str(rand_color_int()), "1493172224", "-1", "1.5e3"]))
        if rng.random() < 0.6:
            fields.append(str(rng.choice([0, 1, 2])))
        items.append("[" + ",".join(fields[: rng.randint(4, 6)]) + "]")
    return "[" + ",".join(items) + "]"


def rand_matrix():
    n = rng.choice([20, 20, 20, 19, 21, 3, 0])
    values = [json_number(rand_float("small")) for _ in range(n)]
    sep = rng.choice([" ", ",", "  ", "\t", "\u3000", ", "])
    return sep.join(values)


def rand_actions():
    if rng.random() < 0.2:
        return rng.choice(["", "[]", "[{\"name\":\"a\",\"label\":\"x\",}]", "x" * 5000, "[1]"])
    entries = []
    for _ in range(rng.randint(1, 9)):
        name = rng.choice(["archive", "mark.read", "Bad", "a", "a-b_c.d9", "", "9x", "a" * 70])
        label = rng.choice(["Archive", "", "x" * 130, "Mark as read", "\u00e9"])
        extra = ',"extra":1' if rng.random() < 0.1 else ""
        entries.append('{"name":"%s","label":"%s"%s}' % (name, label, extra))
    return "[" + ",".join(entries) + "]"


def rand_value(name):
    if name in ("TextSpans",):
        return S(rand_spans(rng.randint(0, 12)))
    if name == "TextSpanBoxes":
        return S(rand_boxes(rng.randint(0, 12)))
    if name == "BoxShadows":
        return S(rand_shadows())
    if name in ("BackgroundGradient", "BorderGradient"):
        return S(rand_gradients())
    if name in ("FilterColorMatrix", "BackdropColorMatrix"):
        return S(rand_matrix())
    if name == "AccessibilityActions":
        return S(rand_actions())
    if name == "Cursor":
        return S(rng.choice(["pointer", "text", "grab", "grabbing", "not-allowed", "crosshair", "wait", "progress",
                             "move", "ew-resize", "col-resize", "ns-resize", "row-resize", "default", "help", ""]))
    if name == "FontSmoothing":
        return S(rng.choice(["antialiased", "auto", ""]))
    if name == "NativeRef":
        return S(rng.choice(["a", "b", "c"]))
    if name == "CaptureKeys":
        return S(rng.choice(["Enter,Escape", "", "x" * 600, "Tab"]))
    if name in STRUCTURED:
        if rng.random() < 0.9:
            return S(rand_text())
    if name in COLOR_KEYS:
        r = rng.random()
        if r < 0.8:
            return "I:%d" % rand_color_int()
        if r < 0.9:
            return "F:" + f64hex(rng.choice([4294901760.0, -1.0, 1e20, float("nan"), 0.5]))
        return S("red")
    r = rng.random()
    if r < 0.35:
        return "I:%d" % rng.choice([0, 1, 2, 3, 4, 5, -1, 12, 24, 700, rng.randint(-1000, 1000), 2 ** 33])
    if r < 0.75:
        return "F:" + f64hex(rand_float())
    if r < 0.92:
        return "B:%d" % rng.randint(0, 1)
    if r < 0.97:
        return S(rand_text())
    return Y(rng.randbytes(rng.randint(0, 4)))


def rand_key():
    if rng.random() < 0.92:
        name = rng.choice(RELEVANT)
        return KEY[name], name
    key = rng.choice(ALL_KEYS)
    return key, None


def rand_props(count=None):
    if count is None:
        count = rng.choice([0, 1, 2, 3, 4, 6, 8])
    tokens = []
    for _ in range(count):
        key, name = rand_key()
        tokens.append(str(key))
        tokens.append(rand_value(name or ""))
    return "%d %s" % (count, " ".join(tokens))


def rand_kind():
    return rng.choice([2, 3, 4, 4, 5, 6, 7, 8, 9, 11, 11, 12, 14, 15, 18, 26, 27, 28, 29, 31, 32, rng.randint(1, 32)])


def x(value):
    return x32(value)


def rand_x():
    return x(rand_float())


def rand_str_for_parse():
    choices = ["1", "+1", "-0", "1e10", "1E-3", ".5", "5.", "inf", "-Infinity", "NaN", "nan", "1_0", " 1", "1 ", "",
               "0x10", "1e", "e5", "3.4028236e38", "1e-46", "18446744073709551615", "18446744073709551616",
               "-9223372036854775808", "9223372036854775808", "+-1", "00012", "1.0000000000000000000000001",
               "4.9406564584124654e-324", "2.2250738585072011e-308", "0.1", "16777217", "123456789012345678901234567890"]
    if rng.random() < 0.7:
        return rng.choice(choices)
    return "".join(rng.choice("0123456789.eE+-") for _ in range(rng.randint(1, 12)))


def rand_json():
    def value(depth):
        r = rng.random()
        if depth > 3 or r < 0.3:
            return rng.choice(["null", "true", "false", "0", "-0", "1.5", "-12", "1e400", "18446744073709551615",
                               "18446744073709551616", "-9223372036854775809", "1E2", "0.1", "\"a\\u00e9\\n\"",
                               "\"\\ud83d\\ude00\"", "\"\\ud83d\"", "123456789012345678901234567890.5", "\"é\"",
                               "2.5e-308", "1e-400", "-1e309"])
        if r < 0.6:
            return "[" + ",".join(value(depth + 1) for _ in range(rng.randint(0, 3))) + "]"
        keys = ["a", "b", "a", "name", "é", ""]
        return "{" + ",".join('"%s":%s' % (rng.choice(keys), value(depth + 1)) for _ in range(rng.randint(0, 3))) + "}"
    text = value(0)
    r = rng.random()
    if r < 0.1:
        text = text + rng.choice([",", " ", "x", "\n"])
    elif r < 0.15:
        text = text[:-1]
    elif r < 0.18:
        text = "[" * 130 + "]" * 130
    return text


def wire_payload():
    if rng.random() < 0.3:
        return bytes(rng.randbytes(rng.randint(0, 12)))
    out = bytearray()
    count = rng.randint(0, 4)
    out += struct.pack("<H", count)
    for _ in range(count):
        key = rng.choice([b"a", b"b", b"name", b"1x", b"", b"a", b"\xff"])
        out += struct.pack("<H", len(key)) + key
        tag = rng.choice([1, 2, 3, 4, 5, 9])
        out.append(tag)
        if tag in (1, 5):
            data = rng.choice([b"x", b"", "é".encode(), b"\xff\xfe"])
            out += struct.pack("<I", len(data)) + data
        elif tag == 2:
            out += struct.pack("<q", rng.randint(-2 ** 63, 2 ** 63 - 1))
        elif tag == 3:
            out += struct.pack("<d", rng.choice([1.5, -0.0, float("nan"), 1e300]))
        elif tag == 4:
            out.append(rng.choice([0, 1, 2]))
    if rng.random() < 0.2:
        out += b"\x00"
    if rng.random() < 0.1 and out:
        out = out[:-1]
    return bytes(out)


def strlist_payload():
    if rng.random() < 0.3:
        return bytes(rng.randbytes(rng.randint(0, 10)))
    items = [rng.choice(["um", "dois", "três", "", "\xff"]).encode("latin-1" if rng.random() < 0.1 else "utf-8")
             for _ in range(rng.randint(0, 3))]
    out = struct.pack("<I", len(items))
    for item in items:
        out += struct.pack("<I", len(item)) + item
    return out


def function_case():
    op = rng.choice(["pf32", "pf64", "pusize", "pi64", "case", "char", "json", "color", "rect", "affine", "radii",
                     "deco", "deco", "deco", "grad", "shadows", "matrix", "xform", "props", "wire", "strlist",
                     "text", "text", "text", "a11y", "a11y", "cursor", "idmap", "jnum", "jnum", "jstr"])
    if op in ("pf32", "pf64", "pusize", "pi64"):
        return "%s %s" % (op, S(rand_str_for_parse()))
    if op == "case":
        return "case %s" % S(rand_text() + rng.choice(["", "Σ", "ΣΣ", "aΣ", " Σ "]))
    if op == "char":
        cp = rng.choice([rng.randint(0, 0x7F), rng.randint(0x80, 0x2FFF), rng.randint(0x3000, 0x10FFFF)])
        if 0xD800 <= cp <= 0xDFFF:
            cp = 0x41
        return "char %d" % cp
    if op == "json":
        return "json %s" % S(rand_json())
    if op == "color":
        return "color %d %d %s %s %d" % (rng.randint(0, 0xFFFFFFFF), rng.randint(0, 0xFFFFFFFF),
                                         x(rand_float("small")), x(rand_float("small")), rand_color_int())
    if op == "rect":
        return "rect %s %s %s %s %s" % (" ".join(rand_x() for _ in range(4)), " ".join(rand_x() for _ in range(4)),
                                        x(rng.choice([1.0, 2.0, 1.5, 1.25, 3.0, 0.0])),
                                        " ".join(rand_x() for _ in range(2)), x(rand_float("small")))
    if op == "affine":
        def affine():
            return " ".join(x(rand_float("small") if rng.random() < 0.7 else rand_float()) for _ in range(6))
        return "affine %s %s %s %s %s" % (affine(), affine(), " ".join(rand_x() for _ in range(2)), rand_x(),
                                          " ".join(rand_x() for _ in range(4)))
    if op == "radii":
        return "radii %s %s %s" % (" ".join(rand_x() for _ in range(4)), " ".join(rand_x() for _ in range(2)),
                                   x(rand_float("small")))
    if op == "deco":
        return "deco %d %s" % (rand_kind(), rand_props(rng.randint(0, 10)))
    if op == "grad":
        return "grad %s %s" % (S(rand_gradients()), " ".join(x(rng.choice([200.0, 100.0, 0.0, 33.3, -5.0])) for _ in range(2)))
    if op == "shadows":
        return "shadows %s" % S(rand_shadows())
    if op == "matrix":
        return "matrix %s" % S(rand_matrix())
    if op == "xform":
        return "xform %s %s %s" % (rand_props(), " ".join(rand_x() for _ in range(2)),
                                   " ".join(x(rand_float("small")) for _ in range(5)))
    if op == "props":
        def overlay():
            return "-" if rng.random() < 0.5 else rand_props()
        return "props %s %s %s %s" % (rand_props(), overlay(), overlay(), overlay())
    if op == "wire":
        return "wire %s" % Y(wire_payload())
    if op == "strlist":
        return "strlist %s" % Y(strlist_payload())
    if op == "text":
        props = rand_props(rng.randint(1, 8))
        if rng.random() < 0.8:
            text = rand_text() or "a"
            extra = ["%d %s" % (KEY["Text"], S(text))]
            n = 1
            if rng.random() < 0.6:
                extra.append("%d %s" % (KEY["TextSpans"], S(rand_spans(len(text)))))
                n += 1
            if rng.random() < 0.5:
                extra.append("%d %s" % (KEY["TextSpanBoxes"], S(rand_boxes(len(text)))))
                n += 1
            count, rest = props.split(" ", 1) if " " in props else (props, "")
            props = "%d %s %s" % (int(count) + n, rest, " ".join(extra))
        color = rng.choice(["N", "I:%d" % rand_color_int()])
        return "text %d %s %s %s %s %d" % (rng.choice([4, 5, 6, rand_kind()]), x(rng.choice([1.0, 1.5, 0.0, -1.0, 2.0])),
                                          props, x(rng.choice([0.0, 100.0, 37.5, float("inf")])), color,
                                          rng.choice([1, 2, 3, 4, 0]))
    if op == "a11y":
        return "a11y %d %d %s" % (rand_kind(), rng.randint(0, 1), rand_props(rng.randint(0, 9)))
    if op == "cursor":
        return "cursor %s" % S(rng.choice(["pointer", "text", "wait", "progress", "x", "", "ew-resize", "row-resize"]))
    if op == "jnum":
        r = rng.random()
        if r < 0.3:
            value = struct.unpack("<d", struct.pack("<Q", rng.getrandbits(64)))[0]
        elif r < 0.5:
            value = float(f32_bits_to_float(rng.getrandbits(32)))
        elif r < 0.7:
            value = rng.choice([1.0, 2.0, 0.5]) * 2.0 ** rng.randint(-80, 80) * rng.choice([1, -1])
        elif r < 0.85:
            value = rng.randint(1, 99999) * 10.0 ** rng.randint(-9, 22)
        else:
            value = rng.choice([0.0, -0.0, 1e15, 1e16, 1e17, 9.999999999999999e15, 1e-5, 1e-6, 1.5e-5, 123456.789,
                                5e-324, 1.7976931348623157e308, 2.2250738585072014e-308, 0.1, 1 / 3, 100.0,
                                float("inf"), float("nan")])
        return "jnum F:" + f64hex(value)
    if op == "jstr":
        text = rand_text() + "".join(rng.choice(['"', "\\", "\n", "\t", "\x01", "\x1f", "\x7f", "/", "\u2028", "é"])
                                     for _ in range(rng.randint(0, 4)))
        return "jstr " + S(text)
    if op == "idmap":
        ops = []
        keys = [rng.randint(0, 50) for _ in range(8)] + [rng.randint(0, 2 ** 64 - 1) for _ in range(4)]
        for _ in range(rng.randint(1, 120)):
            r = rng.random()
            key = rng.choice(keys) if rng.random() < 0.7 else rng.randint(0, 300)
            if r < 0.5:
                ops.append("i%d" % key)
            elif r < 0.8:
                ops.append("r%d" % key)
            elif r < 0.9:
                ops.append("e%d" % key)
            elif r < 0.93:
                ops.append("c")
            else:
                ops.append("p")
        ops.append("p")
        return "idmap %d %s" % (len(ops), " ".join(ops))
    raise AssertionError(op)


# ---- scene scripts ------------------------------------------------------------------


class SceneGen:
    def __init__(self):
        self.ids = []
        self.next_id = 1
        self.lines = []

    def node_props(self, kind):
        props = rand_props(rng.choice([0, 1, 2, 3, 5]))
        if kind in (4, 5) and rng.random() < 0.85:
            count, rest = props.split(" ", 1) if " " in props else (props, "")
            text = rand_text() or "Go"
            props = "%d %s %d %s" % (int(count) + 1, rest, KEY["Text"], S(text))
        return props

    def create(self):
        kind = rand_kind()
        node_id = rng.choice([self.next_id, self.next_id, rng.choice(self.ids)]) if self.ids else self.next_id
        # Parents always have smaller ids: the engine never builds a cycle.
        smaller = [i for i in self.ids if i < node_id]
        parent = rng.choice(smaller) if smaller and rng.random() < 0.9 else rng.choice([0, 999])
        if node_id == self.next_id:
            self.next_id += 1
        if node_id not in self.ids:
            self.ids.append(node_id)
        return "m create %d %d %d %d %s" % (node_id, parent, rng.randint(0, 5), kind, self.node_props(kind))

    def mutation(self):
        r = rng.random()
        if not self.ids or r < 0.3:
            return self.create()
        node = rng.choice(self.ids + [12345])
        if r < 0.34:
            if node == 1 and rng.random() < 0.8:
                node = rng.choice(self.ids)
            return "m remove %d" % node
        if r < 0.7:
            key, name = rand_key()
            value = "N" if rng.random() < 0.15 else rand_value(name or "")
            return "m update %d %d %s" % (node, key, value)
        if r < 0.78:
            return "m move %d %d %d" % (node, rng.choice([i for i in self.ids if i < node] + [0]), rng.randint(0, 5))
        if r < 0.97:
            frame = [rng.choice([0.0, 16.0, 16.42, 77.42, 33.3, rng.uniform(0, 400)]) for _ in range(2)]
            frame += [rng.choice([0.0, 100.0, 61.0, 368.0, rng.uniform(0, 500)]) for _ in range(2)]
            return "m layout %d %s" % (node, " ".join(x(v) for v in frame))
        return "m root %d" % node

    def batch(self):
        mutations = [self.mutation() for _ in range(rng.randint(1, 14))]
        self.lines.append("apply %d" % len(mutations))
        self.lines.extend(mutations)

    def ids_list(self, maximum=3):
        chosen = [rng.choice(self.ids + [777]) for _ in range(rng.randint(0, maximum))] if self.ids else []
        return "%d %s" % (len(chosen), " ".join(str(i) for i in chosen))

    def some_id(self):
        return rng.choice(self.ids + [555]) if self.ids else 555

    def op(self):
        r = rng.random()
        if r < 0.35:
            self.batch()
        elif r < 0.55:
            self.lines.append("flush %d" % rng.choice([1, 1, 2]))
        elif r < 0.6:
            self.lines.append("query")
        elif r < 0.63:
            self.lines.append("changes")
        elif r < 0.66:
            self.lines.append("layer_override %d %d %s %s %d" % (
                self.some_id(), rng.randint(0, 1), x(rng.choice([1.0, 0.5, 0.0, 2.0])),
                " ".join(x(v) for v in rng.choice([[1, 0, 0, 1, 0, 0], [1, 0, 0, 1, 100, 0], [2, 0, 0, 2, 0, 0],
                                                    [0, 0, 0, 0, 0, 0]])), rng.randint(0, 1)))
        elif r < 0.68:
            self.lines.append("text_painted %d %d" % (self.some_id(), rng.randint(0, 1)))
        elif r < 0.71:
            values = []
            for _ in range(6):
                values.append(rng.choice(["-", x(rand_float("small"))]) if rng.random() < 0.6 else "-")
            self.lines.append("motion %d %s" % (self.some_id(), " ".join(values)))
        elif r < 0.75:
            overlay = "-" if rng.random() < 0.3 else rand_props(rng.randint(0, 3))
            self.lines.append("style_overlay %d %d %s" % (self.some_id(), rng.randint(0, 2), overlay))
        elif r < 0.77:
            boxes = []
            for _ in range(rng.randint(0, 2)):
                boxes.append("%s %s %s %s %s" % (
                    " ".join(rand_x() for _ in range(4)), " ".join(x(rand_float("small")) for _ in range(4)),
                    rng.choice(["-", "%s %s %s %s %d %d" % (x(1.0), x(2.0), x(3.0), x(0.0), rand_color_int(), 0)]),
                    rng.choice(["N", "I:%d" % rand_color_int()]),
                    rng.choice(["-", " ".join(rand_x() for _ in range(4))])))
            self.lines.append("backdrop %d %d %s" % (self.some_id(), len(boxes), " ".join(boxes)))
        elif r < 0.79:
            self.lines.append("fill_composited %d %d" % (self.some_id(), rng.randint(0, 1)))
        elif r < 0.82:
            self.lines.append("%s %s" % (rng.choice(["overlays", "passive", "window_roots", "host_overlays"]),
                                         self.ids_list()))
        elif r < 0.83:
            self.lines.append("pointer_root %s" % rng.choice(["-", str(self.some_id())]))
        elif r < 0.85:
            self.lines.append("scroll_offset %d %s %s" % (self.some_id(), rand_x(), rand_x()))
        elif r < 0.88:
            action = rng.choice(["-", "0 %d 2" % self.some_id(), "1 %d" % self.some_id(), "4 7"])
            self.lines.append("synthetic %d %d %s %s %d %s" % (
                self.some_id(), rand_kind(), rand_props(rng.randint(0, 2)), " ".join(rand_x() for _ in range(4)),
                rng.randint(0, 3), action))
        elif r < 0.9:
            self.lines.append("remove_synthetic %d" % rng.choice([self.some_id(), 2 ** 63 + rng.randint(1, 4)]))
        elif r < 0.93:
            key, name = rand_key()
            self.lines.append("set_prop %d %d %s" % (self.some_id(), key,
                                                     "N" if rng.random() < 0.2 else rand_value(name or "")))
        elif r < 0.94:
            self.lines.append("synthetic_frame %d %s" % (rng.choice([self.some_id(), 2 ** 63 + 1]),
                                                         " ".join(rand_x() for _ in range(4))))
        elif r < 0.95:
            self.lines.append("invalidate_all")
        elif r < 0.96:
            self.lines.append("touch %d %d" % (self.some_id(), rng.randint(0, 0x1FF)))
        elif r < 0.97:
            self.lines.append("clear")
        else:
            self.lines.append("environment %s %s" % (x(rng.choice([1.0, 2.0, 1.25, 1.5])),
                                                     x(rng.choice([1.0, 1.5, 0.8]))))

    def script(self):
        self.lines.append("scene")
        # A mounted root first (most real frames have one), then random work.
        root = ["m root 1", "m create 1 0 0 %d %s" % (rng.choice([1, 2, 11, 8]), self.node_props(2)),
                "m layout 1 %s %s %s %s" % (x(0.0), x(0.0), x(400.0), x(300.0))]
        self.ids.append(1)
        self.next_id = 2
        mutations = root + [self.create() for _ in range(rng.randint(2, 12))]
        mutations += ["m layout %d %s %s %s %s" % (i, x(rng.choice([0.0, 8.0, 16.42])), x(rng.uniform(0, 280)),
                                                    x(rng.choice([100.0, 368.0, 61.0])), x(rng.choice([20.0, 48.0, 61.0])))
                      for i in self.ids if i != 1]
        self.lines.append("apply %d" % len(mutations))
        self.lines.extend(mutations)
        self.lines.append("flush 1")
        self.lines.append("query")
        self.lines.append("flush 1")
        for _ in range(rng.randint(5, 40)):
            self.op()
        self.lines.append("flush 1")
        self.lines.append("query")
        self.lines.append("changes")
        self.lines.append("endscene")
        return self.lines


def main():
    out = sys.stdout
    for _ in range(COUNT):
        out.write(function_case() + "\n")
    for _ in range(max(1, COUNT // 25)):
        for line in SceneGen().script():
            out.write(line + "\n")


main()
