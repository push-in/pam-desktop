#!/usr/bin/env python3
"""Seeded stage 5f parity cases: `m*` function cases for the canvas parser,
backdrop compositing, web view and clock helpers, and `media` … `endmedia`
scripts that drive the images, drawings, media and web view controllers.
recorder/src/media.rs and driver_media.c replay them (run_media.sh).

Usage: python3 gen_media_cases.py <pd_keys.h> <seed> <count> > cases.txt
"""
import json
import math
import random
import re
import struct
import sys

KEYS_HEADER, SEED, COUNT = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
rng = random.Random(SEED * 7919 + 5)

KEY = {}
for name, value in re.findall(r"X\((\w+), (\d+)\)", open(KEYS_HEADER, encoding="utf-8").read().split("PD_KEY_NAMES")[1]):
    KEY[name] = int(value)


def f32_bits(value):
    return struct.unpack("<I", struct.pack("<f", value))[0]


def x32(value):
    return "x%08x" % f32_bits(value)


def f64hex(value):
    return "%016x" % struct.unpack("<Q", struct.pack("<d", value))[0]


def S(text):
    return "S:" + text.encode("utf-8").hex()


def Y(data):
    return "Y:" + bytes(data).hex()


def pick(*items):
    return rng.choice(items)


def rand_float(lo=-50.0, hi=500.0):
    r = rng.random()
    if r < 0.04:
        return pick(float("nan"), float("inf"), -float("inf"), -0.0)
    if r < 0.4:
        return float(rng.randint(int(lo), int(hi)))
    return round(rng.uniform(lo, hi), pick(1, 2, 3, 6))


def color_hex():
    return "%08x" % pick(0, 0xFFFFFFFF, 0x000000FF, 0xFF000080, rng.randint(0, 0xFFFFFFFF))


# ---- function cases -----------------------------------------------------------------------

def json_num(lo=-20.0, hi=300.0):
    r = rng.random()
    if r < 0.05:
        return pick("1e40", "-1e40", "\"7\"", "null", "true", "1e-50")
    if r < 0.5:
        return str(rng.randint(int(lo), int(hi)))
    return repr(round(rng.uniform(lo, hi), pick(1, 2, 5)))


def json_color():
    return pick(str(rng.randint(0, 0xFFFFFFFF)), str(-rng.randint(1, 2 ** 31)), "4278190335", "1.5e9", "\"red\"",
                str(2 ** 40 + 3), "-0.5")


def valid_path():
    n = lambda: pick(str(rng.randint(-10, 300)), "%.2f" % rng.uniform(-10, 300), "1e2", "-.5", "+3")
    parts = ["M %s %s" % (n(), n())]
    for _ in range(rng.randint(0, 6)):
        cmd = pick("M", "L", "L", "C", "Q", "Z")
        count = {"M": 2, "L": 2, "C": 6, "Q": 4, "Z": 0}[cmd]
        parts.append(cmd + pick(" ", "") + pick(" ", "\t").join(n() for _ in range(count)))
    return pick(" ", "").join(parts)


def rand_path():
    if rng.random() < 0.7:
        return valid_path()
    parts = []
    for _ in range(rng.randint(0, 6)):
        cmd = pick("M", "L", "C", "Q", "Z", "m", "X", "L")
        n = {"M": 2, "L": 2, "C": 6, "Q": 4, "Z": 0}.get(cmd, rng.randint(0, 3))
        if rng.random() < 0.1:
            n = max(0, n - 1)
        parts.append(cmd + pick(" ", "", ",") + " ".join(json_num(-10, 200).strip('"') for _ in range(n)))
    return pick(" ", "", ",").join(parts)


def canvas_object():
    kind = pick(1, 2, 3, 4, 5, 5, 5, 6, 0, 7, 1.9, "\"1\"")
    fields = {"kind": str(kind)}
    names = ["x", "y", "width", "height", "radius", "centerX", "centerY", "startX", "startY", "endX", "endY", "size",
             "weight", "align"]
    for name in rng.sample(names, rng.randint(0, len(names))):
        fields[name] = json_num()
    if rng.random() < 0.8:
        fields["color"] = json_color()
    if kind == 5 or rng.random() < 0.1:
        fields["path"] = json.dumps(rand_path()) if rng.random() < 0.9 else "5"
        if rng.random() < 0.4:
            g = {"start": json_color(), "end": json_color()}
            for name in ("x0", "y0", "x1", "y1"):
                if rng.random() < 0.85:
                    g[name] = json_num()
            if rng.random() < 0.15:
                g.pop(pick("start", "end"))
            fields["gradient"] = "{" + ",".join("\"%s\":%s" % kv for kv in g.items()) + "}"
        elif rng.random() < 0.7:
            fields["fill"] = json_color()
        if rng.random() < 0.6:
            fields["stroke"] = json_color()
    if kind == 6 or rng.random() < 0.1:
        fields["text"] = json.dumps(pick("Olá", "", "日本語", "a\tb", "x" * 40, "😀"))
        if rng.random() < 0.6:
            fields["family"] = json.dumps(pick("Inter", "", "monospace"))
    return "{" + ",".join("\"%s\":%s" % kv for kv in fields.items()) + "}"


def canvas_json():
    r = rng.random()
    if r < 0.05:
        return pick("", "[", "{}", "null", "[1,2]", "[[]]", "not json")
    return "[" + ",".join(canvas_object() for _ in range(rng.randint(0, 6))) + "]"


URLS = ["https://example.com/a", "http://example.com", "https://Example.COM:8080/x?y#z", "https://user:pw@host.org/",
        "about:blank", "data:text/html,hi", "javascript:alert(1)", "ftp://x.org", "https://[::1]/", "https://",
        "example.com/a", "", "https://sub.example.com/p", "HTTPS://EXAMPLE.com", "https://exa mple.com",
        "https://example.com.evil.org/", "file:///etc/passwd", "https://ação.br/x", "https://x.org:99999/"]
HOSTS = ["example.com", "*.example.com", "sub.example.com", "x.org", "EXAMPLE.COM", "", "*", "host.org"]


def function_case():
    r = rng.random()
    if r < 0.3:
        return "mcanvas " + S(canvas_json())
    if r < 0.5:
        width, height = rng.randint(1, 20), rng.randint(1, 16)
        scale = pick(1.0, 2.0, 1.5, 1.25)
        boxes = []
        for _ in range(rng.randint(0, 3)):
            rect = [rng.uniform(-4, width / scale), rng.uniform(-4, height / scale), rng.uniform(0, width),
                    rng.uniform(0, height)]
            parts = [x32(v) for v in rect] + [x32(pick(0.0, 2.0, rng.uniform(0, 12))) for _ in range(4)]
            if rng.random() < 0.6:
                parts += ["1", x32(rng.uniform(-4, 4)), x32(rng.uniform(-4, 4)), x32(pick(0.0, rng.uniform(0, 8))),
                          x32(rng.uniform(-3, 3)), pick(color_hex(), "-"), pick("0", "0", "1")]
            else:
                parts.append("0")
            parts.append(pick(color_hex(), "-"))
            if rng.random() < 0.3:
                parts += ["1"] + [x32(v) for v in (rng.uniform(-2, 8), rng.uniform(-2, 8), rng.uniform(0, 20),
                                                   rng.uniform(0, 20))]
            else:
                parts.append("0")
            boxes.append(" ".join(parts))
        return "mcomposite %d %d %d %s %s %d %s %s %d" % (
            width, height, pick(0, 0, 4, 12), x32(pick(0.0, 0.5, 1.0, 3.0, rng.uniform(0, 12), 40.0)),
            pick(color_hex(), "-"), len(boxes), " ".join(boxes), x32(scale), rng.randint(1, 2 ** 40))
    if r < 0.58:
        return "mskia %s %s" % (color_hex(), color_hex())
    if r < 0.64:
        return "mboxes " + x32(pick(0.0, -1.0, 0.3, 1.0, 2.5, 100.0, float("nan"), rng.uniform(0, 30)))
    if r < 0.74:
        return "mhost " + S(pick(*URLS))
    if r < 0.88:
        hosts = [pick(*HOSTS) for _ in range(rng.randint(0, 3))]
        return "mallowed %d %s %s" % (len(hosts), " ".join(S(h) for h in hosts), S(pick(*URLS)))
    return "mclock " + f64hex(pick(0.0, -1.0, 59.9, 60.0, 3599.5, 3600.0, 86400 * 3.0, float("nan"), float("inf"),
                                   -float("inf"), 1e300, rng.uniform(0, 10000), 0.49, 0.5))


# ---- controller scripts ---------------------------------------------------------------------

IMAGE_SOURCES = ["", "https://example.com/a.png", "http://example.com/b.png", "data:image/png;base64,iVBORw0KGgo=",
                 "data:image/png;base64,iVBORw0KGgo", "data:image/png;base64,!!", "data:,", "DATA:image/gif;base64,R0lG",
                 "data:text/plain,hello%20x", "asset://logo.png", "asset://../x.png", "asset://", "pam-file://a.png",
                 "pam-file://missing.png", "pam-file://../a.png", "file:///nonexistent/x.png", "file://localhost/tmp/y",
                 "file://remote/x.png", "/abs/path.png", "relative.png", "ftp://x/y.png", "https://example.com/a.png 2x"]
SOURCE_SETS = ["a.png 1x, b.png 2x", "https://example.com/s.png 320w, https://example.com/l.png 1024w", "", "x.png",
               "a.png 1.5x,b.png 3x", "asset://logo.png 2x", " , nope 2y", "a.png NaNx"]
MEDIA_SOURCES = ["", "https://example.com/v.mp4", "http://example.com/v.webm", " https://example.com/v.mp4 ",
                 "pam-file://clip.mp4", "pam-file://missing.mp4", "asset://clip.mp4", "asset://../clip.mp4",
                 "file:///nonexistent/v.mp4", "file://localhost/nonexistent", "/abs/v.mp4", "rtsp://x", "clip.mp4",
                 "pam-file://dir"]
WEB_SOURCES = ["", "https://example.com/", "http://example.com/x", "<p>hi</p>", "about:blank", "javascript:1",
               "https://sub.example.com/p?q=1", "data:text/html,x", "  https://x.org  "]


def V(kind, value=None):
    if kind == "S":
        return S(value)
    if kind == "I":
        return "I:%d" % value
    if kind == "F":
        return "F:" + f64hex(value)
    return "B:%d" % (1 if value else 0)


def rand_bool():
    return V("B", rng.random() < 0.5)


def handlers(names):
    return [(KEY[n], "B:1") for n in names if n in KEY and rng.random() < 0.7]


def image_props():
    props = [(KEY["Source"], S(pick(*IMAGE_SOURCES)))]
    if rng.random() < 0.3:
        props.append((KEY["ImageSourceSet"], S(pick(*SOURCE_SETS))))
    if rng.random() < 0.3:
        props.append((KEY["ImageDefaultSource"], S(pick(*IMAGE_SOURCES))))
    if rng.random() < 0.2:
        props.append((KEY["ImageLoadingIndicatorSource"], S(pick(*IMAGE_SOURCES))))
    if rng.random() < 0.5:
        props.append((KEY["ImageFit"], V("I", rng.randint(-1, 5))))
    if rng.random() < 0.4:
        props.append((KEY["ImageCachePolicy"], V("I", rng.randint(0, 4))))
    if rng.random() < 0.5:
        props.append((KEY["ImageFadeDurationMs"], V("I", pick(0, 150, 300, -5, 1000))))
    if rng.random() < 0.2:
        props.append((KEY["ImageResizeMultiplier"], V("F", rand_float(-1, 4))))
    if rng.random() < 0.3:
        props.append((KEY["TintColor"], V("I", rng.randint(-(2 ** 31), 2 ** 32 - 1))))
    if rng.random() < 0.1:
        props.append((KEY["ImageRequestHeaders"], S("X-A: 1")))
    props += handlers(["OnImageLoad", "OnImageLoadStart", "OnImageLoadEnd", "OnImageError", "OnImageProgress"])
    return props


def media_props():
    props = [(KEY["MediaSource"], S(pick(*MEDIA_SOURCES)))]
    for name in ("MediaAutoPlay", "MediaControls", "MediaLoop", "MediaMuted", "MediaIdleSurface",
                 "MediaKeepAliveWhenCovered", "MediaCacheStreaming", "MediaCacheDownloadWhilePlaying",
                 "MediaCachePinOffline"):
        if name in KEY and rng.random() < 0.35:
            props.append((KEY[name], rand_bool()))
    if rng.random() < 0.4:
        props.append((KEY["MediaAutoPlayGroup"], S(pick("g1", "g2", ""))))
    if rng.random() < 0.4:
        props.append((KEY["MediaAutoPlayVisible"], V("F", pick(0.0, 0.5, 1.0, rng.uniform(0, 1.2)))))
    if rng.random() < 0.4:
        props.append((KEY["MediaCachePolicy"], V("I", rng.randint(0, 4))))
    if rng.random() < 0.2:
        props.append((KEY["MediaCacheKey"], S(pick("k1", "../k", "", "a/b"))))
    if rng.random() < 0.15:
        props.append((KEY["MediaCacheMaxAgeMs"], V("I", pick(0, 1000, -1))))
    if rng.random() < 0.15:
        props.append((KEY["MediaCacheMaxBytes"], V("I", pick(0, 10, 1 << 20, -4))))
    if rng.random() < 0.15:
        props.append((KEY["MediaCacheChecksum"], S(pick("ABCDEF", "sha256:x", ""))))
    if rng.random() < 0.3:
        props.append((KEY["MediaClock"], S(pick("clk", "", "nope"))))
    if rng.random() < 0.3:
        props.append((KEY["MediaClockFormat"], V("I", rng.randint(0, 3))))
    if rng.random() < 0.3:
        props.append((KEY["MediaProgress"], S(pick("bar", "", "clk"))))
    if rng.random() < 0.3:
        props.append((KEY["MediaPlaybackRate"], V("F", rand_float(-1, 4))))
    if rng.random() < 0.3:
        props.append((KEY["MediaVolume"], V("F", rand_float(-1, 2))))
    if rng.random() < 0.3:
        props.append((KEY["MediaCurrentTime"], V("F", rand_float(-5, 120))))
    if rng.random() < 0.2:
        props.append((KEY["MediaThumbnailSource"], S(pick(*IMAGE_SOURCES))))
    if rng.random() < 0.2:
        props.append((KEY["ImageFit"], V("I", rng.randint(0, 4))))
    props += handlers(["OnMediaReady", "OnMediaEnd", "OnMediaError", "OnMediaLoadStart", "OnMediaProgress",
                       "OnMediaBuffering", "OnMediaCacheHit", "OnMediaCacheMiss", "OnMediaCacheProgress",
                       "OnMediaCacheReady"])
    return props


def web_props():
    props = [(KEY["WebViewSource"], S(pick(*WEB_SOURCES)))]
    if rng.random() < 0.5:
        props.append((KEY["WebViewAllowedHosts"], S("\n".join(pick(*HOSTS) for _ in range(rng.randint(0, 3))))))
    for name in ("WebViewJavaScriptEnabled", "WebViewDomStorageEnabled", "WebViewAllowsInlineMedia", "ScrollEnabled"):
        if rng.random() < 0.3:
            props.append((KEY[name], rand_bool()))
    if rng.random() < 0.3:
        props.append((KEY["WebViewUserAgent"], S(pick("UA/1", "", "ação"))))
    if rng.random() < 0.3:
        props.append((KEY["WebViewInjectedJavaScript"], S(pick("window.x=1;", "", "1"))))
    props += handlers(["OnWebViewLoad", "OnWebViewError", "OnWebViewMessage"])
    return props


def drawing_props(kind):
    props = []
    if kind == 31:
        props.append((KEY["CanvasCommands"], S(canvas_json())))
        if rng.random() < 0.4:
            props.append((KEY["CanvasBitmap"], rand_bool()))
        if rng.random() < 0.3:
            props.append((KEY["Source"], S(pick(*IMAGE_SOURCES))))
    else:
        for name, value in (("DrawingColor", V("I", rng.randint(-(2 ** 31), 2 ** 32 - 1))),
                            ("DrawingMode", V("I", rng.randint(0, 3))), ("DrawingWidth", V("F", rand_float(-2, 40))),
                            ("Enabled", rand_bool()), ("LayoutDirection", V("I", rng.randint(0, 2))),
                            ("Value", S(pick("", "[]", "[{\"points\":[1,2,3,4],\"width\":3,\"color\":255}]",
                                             "[{\"points\":[1,2],\"erase\":true}]", "garbage")))):
            if rng.random() < 0.5:
                props.append((KEY[name], value))
    props += handlers(["OnChange", "OnNativeEvent"])
    return props


KINDS = {7: image_props, 16: image_props, 28: media_props, 27: web_props, 29: lambda: drawing_props(29),
         31: lambda: drawing_props(31)}
UPDATERS = {7: image_props, 16: image_props, 28: media_props, 27: web_props, 29: lambda: drawing_props(29),
            31: lambda: drawing_props(31)}


def props_token(props):
    return "%d %s" % (len(props), " ".join("%d %s" % kv for kv in props))


class Script:
    def __init__(self):
        self.lines = ["media"]
        self.nodes = {}
        self.next_id = 2
        self.now = 0
        self.frames = {}

    def frame(self, node):
        values = [pick(0.0, 10.0, rng.uniform(0, 600)), pick(0.0, 40.0, rng.uniform(0, 500)),
                  pick(100.0, 320.0, rng.uniform(1, 500)), pick(80.0, 240.0, rng.uniform(1, 400))]
        if rng.random() < 0.8:
            self.frames[node] = values
            return "m layout %d %s" % (node, " ".join(x32(v) for v in values))
        values = [pick(0.0, 10.0, rng.uniform(0, 600)), pick(0.0, 40.0, rng.uniform(-300, 900)),
                  pick(0.0, 100.0, 320.0, rng.uniform(0, 500)), pick(0.0, 80.0, 240.0, rng.uniform(0, 400))]
        return "m layout %d %s" % (node, " ".join(x32(v) for v in values))

    def create(self):
        kind = pick(7, 7, 16, 28, 28, 28, 27, 27, 29, 29, 31, 4, 11)
        node = self.next_id
        self.next_id += 1
        if kind in KINDS:
            props = KINDS[kind]()
        else:
            props = [(KEY["NativeRef"], S(pick("clk", "bar"))), (KEY["Text"], S("0:00"))]
            if rng.random() < 0.5:
                props.append((KEY["TransformOriginX"], V("F", 0.5)))
        self.nodes[node] = kind
        return ["m create %d 1 %d %d %s" % (node, rng.randint(0, 5), kind, props_token(props)), self.frame(node)]

    def mutations(self):
        out = []
        for _ in range(rng.randint(1, 5)):
            r = rng.random()
            if not self.nodes or r < 0.3:
                out += self.create()
            elif r < 0.4:
                node = pick(*self.nodes)
                del self.nodes[node]
                out.append("m remove %d" % node)
            elif r < 0.8:
                node = pick(*self.nodes)
                kind = self.nodes[node]
                props = UPDATERS[kind]() if kind in UPDATERS else [(KEY["NativeRef"], S(pick("clk", "bar")))]
                props = props or [(KEY["Enabled"], rand_bool())]
                key, value = pick(*props)
                out.append("m update %d %d %s" % (node, key, "N" if rng.random() < 0.1 else value))
            else:
                out.append(self.frame(pick(*self.nodes)))
        return out

    def apply(self, mutations):
        self.lines.append("apply %d" % len(mutations))
        self.lines.extend(mutations)

    def some(self, kinds):
        ids = [n for n, k in self.nodes.items() if k in kinds]
        return pick(*ids) if ids and rng.random() < 0.9 else rng.randint(1, self.next_id + 2)

    def op(self):
        r = rng.random()
        if r < 0.2:
            self.apply(self.mutations())
        elif r < 0.32:
            self.lines.append("commit")
        elif r < 0.42:
            self.now += pick(0, 16, 100, 250, 1000, 31000)
            self.lines.append("now %d" % self.now)
        elif r < 0.48:
            self.lines.append("tick")
        elif r < 0.54:
            has = rng.random() < 0.7
            self.lines.append("due %d %s %s" % (has, f64hex(pick(0.0, 1.5, rng.uniform(0, 100), float("nan"))),
                                                f64hex(pick(0.0, 60.0, rng.uniform(0, 200), float("inf")))))
        elif r < 0.58:
            self.lines.append("img_loaded %d %s %s" % (rng.randint(0, 8), x32(rand_float(0, 900)), x32(rand_float(0, 900))))
        elif r < 0.6:
            self.lines.append("img_failed %d %s" % (rng.randint(0, 8), S(pick("decode error", "", "ação"))))
        elif r < 0.63:
            key = rng.randint(0, 8)
            c = rng.random()
            if c < 0.4:
                self.lines.append("img_fetched %d 1 b %s" % (key, Y(rng.randbytes(rng.randint(0, 12)))))
            elif c < 0.7:
                self.lines.append("img_fetched %d 1 f %s" % (key, S(pick("/tmp/x.png", "cache/a"))))
            else:
                self.lines.append("img_fetched %d 0 %s" % (key, S(pick("HTTP 404", "timeout", ""))))
        elif r < 0.65:
            self.lines.append("img_progress %d %d %d" % (rng.randint(0, 8), rng.randint(0, 100), pick(0, 100, 50)))
        elif r < 0.66:
            self.lines.append("img_purge")
        elif r < 0.75:
            node = self.some((28,))
            kind = pick("ready", "rendered", "buffering", "ended", "failed", "playing", "playing")
            extra = ""
            if kind == "ready":
                extra = " %d %d %s" % (pick(0, 640, 1920), pick(0, 360, 1080),
                                       f64hex(pick(0.0, 12.5, 3600.0, float("nan"), float("inf"), -1.0)))
            elif kind in ("buffering", "playing"):
                extra = " %d" % rng.randint(0, 1)
            elif kind == "failed":
                extra = " " + S(pick("codec", "", "ação"))
            self.lines.append("media_event %d %s%s" % (node, kind, extra))
        elif r < 0.77:
            node = self.some((28,))
            if rng.random() < 0.6:
                self.lines.append("media_stored %d %d 1 %s %d" % (node, rng.randint(0, 4), S(pick("/nonexistent/c.mp4", "")),
                                                                rng.randint(0, 5000)))
            else:
                self.lines.append("media_stored %d %d 0 %s" % (node, rng.randint(0, 4), S(pick("HTTP 500", ""))))
        elif r < 0.79:
            self.lines.append("media_progress %d %d %d %d" % (self.some((28,)), rng.randint(0, 4), rng.randint(0, 100),
                                                              pick(0, 100, 7)))
        elif r < 0.81:
            self.lines.append("media_scroll")
        elif r < 0.85:
            self.lines.append("media_evaluate")
        elif r < 0.9:
            node = self.some((27,))
            kind = pick("loaded", "failed", "blocked", "message")
            if kind == "message":
                text = pick("hello", "", "x" * rng.randint(0, 3), "ação")
                self.lines.append("web_event %d message %s %s" % (node, S(text), S(pick(*URLS))))
            elif kind == "failed":
                self.lines.append("web_event %d failed %s" % (node, S(pick("net::ERR", ""))))
            else:
                self.lines.append("web_event %d %s %s" % (node, kind, S(pick(*URLS))))
        elif r < 0.93:
            node = self.some((29, 31))
            frame = self.frames.get(node, [0.0, 0.0, 100.0, 100.0])
            inside = lambda: (frame[0] + rng.uniform(-5, frame[2] + 5), frame[1] + rng.uniform(-5, frame[3] + 5))
            steps = [(0, pick(0, 0, 0, 1))] + [(2, 0)] * rng.randint(0, 6) + [(pick(1, 1, 1, 3, 4), pick(0, 0, 1))]
            for phase, button in steps:
                px, py = inside()
                self.now += rng.randint(0, 20)
                self.lines.append("pointer %d %d %s %s %d" % (phase, button, x32(px), x32(py), self.now))
        elif r < 0.96:
            self.lines.append("pointer %d %d %s %s %d" % (pick(0, 2, 2, 2, 1, 3, 4), pick(0, 0, 0, 1, 2),
                                                          x32(rand_float(-20, 600)), x32(rand_float(-20, 600)),
                                                          self.now + rng.randint(0, 50)))
        elif r < 0.98:
            self.lines.append("draw_flush")
        elif r < 0.99:
            self.lines.append("draw_cancel")
        else:
            self.lines.append(pick("env %s" % x32(pick(1.0, 2.0, 1.5)), "reduced %d" % rng.randint(0, 1),
                                   "viewport %s %s" % (x32(pick(800.0, 300.0)), x32(pick(600.0, 200.0)))))

    def script(self):
        self.apply(["m create 1 0 0 11 0", "m root 1", "m layout 1 %s %s %s %s" % (x32(0), x32(0), x32(800), x32(600))]
                   + self.create() + self.create())
        self.lines.append("commit")
        for _ in range(rng.randint(10, 60)):
            self.op()
        self.lines.append("endmedia")
        return self.lines


def main():
    out = sys.stdout
    for _ in range(COUNT):
        out.write(function_case() + "\n")
    for _ in range(max(1, COUNT // 10)):
        for line in Script().script():
            out.write(line + "\n")


main()
