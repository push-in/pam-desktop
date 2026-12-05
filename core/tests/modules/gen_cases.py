#!/usr/bin/env python3
"""Seeded cases for the stage 5h parity check (core/tests/modules).

Usage: python3 gen_cases.py <seed> <count> > cases.txt

Each case is a script of module calls (timers, storage, device,
permissions, linking, cache, background, toast), i18n catalogue dumps,
long-poll channel sequences and helper calls; recorder/ (Rust) and
driver.c (C) print the same lines for it. Strings travel as `x<hex>`.
Timing is kept unambiguous: a call either answers at once, or its wait
covers the answer, or its delay outlives the case."""
import base64
import json
import random
import struct
import sys

seed, count = int(sys.argv[1]), int(sys.argv[2])
rng = random.Random(seed)


def hx(data):
    if isinstance(data, str):
        data = data.encode("utf-8")
    return "x" + data.hex()


# ---- WireMap encoding -----------------------------------------------------------

def enc_value(value):
    kind, v = value
    if kind == "t":
        b = v.encode("utf-8") if isinstance(v, str) else v
        return b"\x01" + struct.pack("<I", len(b)) + b
    if kind == "i":
        return b"\x02" + struct.pack("<q", v)
    if kind == "f":
        return b"\x03" + struct.pack("<d", v)
    if kind == "b":
        return b"\x04" + bytes([v])
    if kind == "y":
        return b"\x05" + struct.pack("<I", len(v)) + v
    raise ValueError(kind)


def wiremap(entries, sort=True):
    items = list(entries.items())
    if sort:
        items.sort(key=lambda kv: kv[0].encode())
    out = struct.pack("<H", len(items))
    for key, value in items:
        k = key.encode()
        out += struct.pack("<H", len(k)) + k + enc_value(value)
    return out


TEXTS = ["", "a", " ", "pam://x", "https://pam.dev/a?b=c", "café", " pt-BR", "x" * 300,
         "line\nbreak", "\"quoted\"", "emoji \U0001F600", "\t", "key.with-dots_1"]


def rand_text():
    r = rng.random()
    if r < 0.6:
        return rng.choice(TEXTS)
    n = rng.randint(0, 12)
    alphabet = "abcXYZ019 _-./:éç中"
    return "".join(rng.choice(alphabet) for _ in range(n))


def rand_value():
    kind = rng.choice("tttiifby")
    if kind == "t":
        return ("t", rand_text())
    if kind == "i":
        return ("i", rng.choice([0, 1, -1, 2, 7, 9, 10, 250, 249, 60000, 60001, 2**40, -2**63, 2**63 - 1,
                                 rng.randint(-1000, 100000)]))
    if kind == "f":
        return ("f", rng.choice([0.0, -0.0, 1.5, 9.99, 1e300, -1e300, 9.2e18, -9.3e18, 250.7, 3.0]))
    if kind == "b":
        return ("b", rng.randint(0, 1))
    return ("y", bytes(rng.randint(0, 255) for _ in range(rng.randint(0, 6))))


def garbage():
    choices = [
        b"\x01",                                   # truncated count
        b"\x01\x00\x01\x00",                       # truncated key
        b"\x01\x00\x01\x00" + b"1" + b"\x02" + b"\x00" * 8,   # invalid key
        b"\x01\x00\x01\x00" + b"a" + b"\x09",      # invalid tag
        b"\x01\x00\x01\x00" + b"a" + b"\x04\x02",  # invalid boolean
        b"\x01\x00\x01\x00" + b"a" + b"\x03" + struct.pack("<d", float("inf")),
        b"\x01\x00\x01\x00" + b"a" + b"\x01\x02\x00\x00\x00\xff\xfe",  # invalid UTF-8
        wiremap({"a": ("i", 1)}) + b"\x00",        # trailing bytes
        b"\x02\x00" + b"\x01\x00a\x02" + b"\x00" * 8 + b"\x01\x00a\x02" + b"\x00" * 8,  # duplicate
        b"\x00",
        b"\x00\x00",
        bytes(rng.randint(0, 255) for _ in range(rng.randint(1, 10))),
    ]
    return rng.choice(choices)


def payload(keys, extra=0.2):
    if rng.random() < 0.07:
        return garbage()
    if rng.random() < 0.08:
        return b""
    entries = {}
    for key, gen in keys.items():
        if rng.random() < 0.85:
            entries[key] = gen() if gen else rand_value()
    if rng.random() < extra:
        entries[rng.choice(["other", "z", "A1", "key_2"])] = rand_value()
    sort = rng.random() > 0.05
    return wiremap(entries, sort)


# ---- module scripts -------------------------------------------------------------------

class Script:
    def __init__(self):
        self.lines = []
        self.next_id = 1

    def add(self, line):
        self.lines.append(line)

    def call(self, module, method, body, wait=0):
        rid = self.next_id
        self.next_id += 1
        self.add("call %d %s %s %s %d" % (rid, module, hx(method), hx(body), wait))
        return rid


def maybe_method(methods, unknown):
    if rng.random() < 0.06:
        return rng.choice(unknown)
    return rng.choice(methods)


def int_value(choices):
    return lambda: ("i", rng.choice(choices)) if rng.random() < 0.85 else rand_value()


def timers_script(s):
    s.add("new timers")
    timer_ids = [1, 2, 3]
    for _ in range(rng.randint(2, 10)):
        method = maybe_method(["after", "after", "cancel"], ["every", "", "After"])
        if method == "after":
            short = rng.random() < 0.5
            delay = rng.choice([0, 1, 3]) if short else rng.choice([60000, 86400001, 2**40])
            entries = {"milliseconds": ("i", delay)}
            if rng.random() < 0.7:
                entries["timer"] = ("i", rng.choice(timer_ids))
            garbled = rng.random() < 0.05
            body = garbage() if garbled else wiremap(entries)
            # A short delay is answered within the wait; so is a payload
            # without a delay (or none at all).
            s.call("timers", method, body, 2000 if short or garbled else 0)
        else:
            body = payload({"timer": int_value(timer_ids)})
            s.call("timers", method, body, 0)
        r = rng.random()
        if r < 0.08:
            s.add("reset timers")
        elif r < 0.1:
            s.add("drop timers")
            s.add("new timers")


def storage_script(s):
    keys = ["a", "b", "session.user-1_token", "", "a/b", "k" * 128, "k" * 129, "café", "Z"]
    if rng.random() < 0.3:
        content = rng.choice([
            b'{"a":"1","b":"two"}', b'{"a":1}', b"not json", b"{}", b'{"a":"x","a":"y"}',
            b'{"b":"\\u00e9\\n"} ', b"\xff\xfe", b'["a"]', b'{"z":"last","a":"first"}',
        ])
        s.add("writefile %s %s" % (hx("data/storage.json"), hx(content)))
    s.add("new storage")
    for _ in range(rng.randint(2, 8)):
        method = maybe_method(["get", "set", "set"], ["delete", "", "GET"])
        value_gen = lambda: ("t", rng.choice(["v", "", "café", "\"q\"\n", "x" * 70, "\u0001\u001f"]))
        if rng.random() < 0.03:
            value_gen = lambda: ("t", "y" * 262145)
        body = payload({"key": lambda: ("t", rng.choice(keys)) if rng.random() < 0.9 else rand_value(),
                        "value": value_gen})
        s.call("storage", method, body, 5000)
        if rng.random() < 0.1:
            s.add("drop storage")
            s.add("new storage")
    s.add("file %s" % hx("data/storage.json"))
    s.add("tree")


def device_script(s):
    s.add("new device")
    for _ in range(rng.randint(2, 7)):
        method = maybe_method(["status", "watch", "next", "next", "stop"], ["poll", ""])
        if method == "watch":
            body = payload({"intervalMs": int_value([10, 1000, 100000, -5])})
            s.call("device", method, body, 0)
        elif method in ("next", "stop"):
            body = payload({"subscription": int_value([1, 2, 3])})
            s.call("device", method, body, 0)
        else:
            s.call("device", method, payload({}), 0)
        if rng.random() < 0.1:
            s.add("reset device")
    s.add("sleep 30")


def permissions_script(s):
    s.add("new permissions")
    for _ in range(rng.randint(1, 6)):
        method = maybe_method(["status", "request", "shouldShowRationale", "openSettings"], ["check", ""])
        s.call("permissions", method, payload({"kind": int_value([0, 1, 5, 9, 10, -1])}), 0)


def linking_script(s):
    initial = rng.choice(["-", hx(""), hx("pam://launch"), hx("  "), hx(" pam://x ")])
    s.add("new linking %s" % initial)
    urls = ["pam://a", "  pam://b  ", "", "   ", "https://x" + "y" * 8200, "u" * 8192, " pam://c "]
    for _ in range(rng.randint(2, 10)):
        r = rng.random()
        if r < 0.4:
            s.add("deliver %s" % hx(rng.choice(urls)))
        elif r < 0.5:
            for i in range(rng.randint(30, 36)):
                s.add("deliver %s" % hx("pam://%d" % i))
        elif r < 0.55:
            s.add("reset linking")
        else:
            method = maybe_method(["initialUrl", "nextUrl", "nextUrl"], ["open", ""])
            s.call("linking", method, payload({}), 0)


def cache_script(s):
    files = [("cache/pam-images-v1/a.bin", 10), ("cache/pam-images-v1/sub/b.bin", 7),
             ("cache/pam-media-v1/song.media", 20), ("cache/pam-media-v1/song.pin", 0),
             ("cache/pam-media-v1/clip.media", 30), ("cache/pam-media-v1/dir/x.bin", 5),
             ("cache/pam-media-v1/dir.pin", 1), ("cache/pam-media-v1/.hidden", 3),
             ("cache/pam-media-v1/plain", 4), ("cache/pam-incoming-shares/s.txt", 9),
             ("cache/other/keep.bin", 11)]
    for path, size in rng.sample(files, rng.randint(0, len(files))):
        s.add("write %s %d" % (hx(path), size))
    s.add("new cache")
    for _ in range(rng.randint(1, 4)):
        method = maybe_method(["usage", "clear"], ["purge", ""])
        s.call("cache", method, payload({"preserveOffline": lambda: ("b", rng.randint(0, 1))}), 0)
    s.add("tree")


def background_script(s):
    s.add("new background")
    s.add("new toast")
    for _ in range(rng.randint(1, 6)):
        if rng.random() < 0.3:
            s.call("toast", rng.choice(["show", "hide", ""]), payload({"message": None}), 0)
        else:
            method = maybe_method(["begin", "end"], ["stop", ""])
            s.call("background", method, payload({"token": int_value([1, 2])}), 0)


def watch_script(s):
    s.add("wnew")
    for _ in range(rng.randint(2, 14)):
        r = rng.random()
        value = wiremap({"state": ("i", rng.randint(0, 9))})
        if r < 0.35:
            s.add("woffer %s" % hx(value))
        elif r < 0.42:
            s.add("wfinish %s" % hx(value))
        elif r < 0.85:
            s.add("wnext %d" % s.next_id)
            s.next_id += 1
        elif r < 0.92:
            s.add("wclose")
        else:
            s.add("wclosed")
    if rng.random() < 0.3:
        s.add("wdrop")
    s.add("wclosed")


LOCALES = ["pt-BR", "pt_PT.UTF-8", "es-419", "es", "ES_es", "fr-CA", "", "  ", "en", "EN-us", "pt@euro",
           "ptx", "p", "es.UTF-8", " pt", " es\t", "x-pt", "pt-", "-pt", "es_419@x", "de",
           "Pt", "PT_br", "\npt\n", "e s"]


def i18n_script(s):
    for _ in range(rng.randint(1, 3)):
        tag = rng.choice(LOCALES)
        if tag.strip() == "" and rng.random() < 0.8:
            env = rng.choice([("LC_ALL", "pt_BR.UTF-8"), ("LC_ALL", "C"), ("LC_NUMERIC", "es_ES"),
                              ("LANG", "fr_FR.UTF-8"), ("LANG", "POSIX"), ("LC_ALL", "")])
            s.add("setenv %s %s" % (env[0], hx(env[1])))
            s.add("i18n %s" % hx(tag))
            s.add("locale")
            s.add("setenv %s -" % env[0])
        else:
            s.add("i18n %s" % hx(tag))


def helper_script(s):
    for _ in range(rng.randint(1, 5)):
        r = rng.random()
        if r < 0.25:
            s.add("canopen %s" % hx(rng.choice([
                "https://pam.dev/docs", "mailto:hi@example.com", "file:///etc/passwd", "javascript:alert(1)",
                "https:", "no scheme", "HTTP://X", "tel:+55", "geo:1,2", "sms:1", ":x", "", "Mailto:a",
                "https://", "htétp:x"])))
        elif r < 0.4:
            s.add("sha %s" % hx(bytes(rng.randint(0, 255) for _ in range(rng.choice([0, 1, 55, 56, 63, 64, 65, 200])))))
        elif r < 0.7:
            s.add("reqmap %s" % hx(payload({"a": None, "b": None})))
        elif r < 0.85:
            s.add("required %s %s" % (hx(payload({"path": None, "size": None})), hx(rng.choice(["path", "size", "data"]))))
        else:
            tz = rng.choice(["-", "America/Sao_Paulo", ":Europe/Lisbon", "::", "/usr/share/zoneinfo/UTC", "", ":"])
            s.add("setenv TZ %s" % (tz if tz == "-" else hx(tz)))
            s.add("tz")
            s.add("setenv TZ -")


# ---- files, http and image (scripted HTTP client) -----------------------------------

def route(s, url, mode="ok", status=200, declared="auto", body=b"", headers=None, chunk=None):
    if mode == "fail":
        # A transport error is text without NUL.
        try:
            body.decode("utf-8")
            ok = b"\0" not in body
        except UnicodeDecodeError:
            ok = False
        if not ok:
            body = rng.choice([b"", b"Connection refused (os error 111)", b"Host not found"])
    if declared == "auto":
        declared = len(body)
    if chunk is None:
        chunk = rng.choice([3, 1000, 65536, 65536])
        if chunk == 3 and len(body) > 1000:
            # 3-byte reads of a large body outlast the case's waits on a slow
            # (sanitizer) build: how far the download got would depend on
            # the machine. Same draw, so the other cases do not change.
            chunk = 1000
    packed = "".join("%s:%s\n" % kv for kv in (headers or []))
    s.add("route %s %s %d %s %d %s %s" % (hx(url), mode, status, "-" if declared is None else declared,
                                           chunk, hx(packed), hx(body)))


def rand_bytes(n):
    return bytes(rng.randint(0, 255) for _ in range(n))


SANDBOX = "data/pam-files/"
FILE_NAMES = ["a.txt", "B.bin", "caf\u00e9.txt", "dir/x.json", "dir/sub/y.png", "Zeta.MD", "notes.txt", "photo.JPEG",
              "noext", ".hidden", "arch.tar.gz"]
BAD_PATHS = ["", " ", "\u00a0", "/abs.txt", "../up.txt", "a/../b", "./a.txt", "a//b", "a\\b", "\u0001x", "x" * 4097,
             "dir/", "out/escape.txt", "esc", "esc/x", "inner/a.txt", "dangling/x", "imports"]


def file_path():
    return rng.choice(FILE_NAMES) if rng.random() < 0.8 else rng.choice(BAD_PATHS)


def sandbox_setup(s):
    for name in rng.sample(FILE_NAMES, rng.randint(0, 5)):
        s.add("writefile %s %s" % (hx(SANDBOX + name), hx(rand_bytes(rng.choice([0, 1, 5, 300, 70000])))))
    s.add("writefile %s %s" % (hx("assets/logo.png"), hx(rand_bytes(40))))
    s.add("writefile %s %s" % (hx("assets/sub/data.json"), hx(b'{"a":1}')))
    s.add("writefile %s %s" % (hx("outside/secret.txt"), hx(b"secret")))
    if rng.random() < 0.6:
        s.add("symlink %s %s" % (hx("../../outside"), hx(SANDBOX + "out")))
        s.add("symlink %s %s" % (hx("../.."), hx(SANDBOX + "esc")))
        s.add("symlink %s %s" % (hx("dir"), hx(SANDBOX + "inner")))
        s.add("symlink %s %s" % (hx("missing/nothing"), hx(SANDBOX + "dangling")))
        s.add("symlink %s %s" % (hx("../../../outside"), hx("assets/away")))


def headers_json(kind):
    r = rng.random()
    if r < 0.1:
        return rng.choice(["[]", "", "not json", "[1]", "null", "{\"a\":1}"])
    entries = {}
    for _ in range(rng.randint(0, 4)):
        name = rng.choice(["X-Token", "x-token", "Accept", "accept", "Content-Type", "Host", "Connection",
                           "Content-Length", "traceparent", "Bad Name", "\u00e7", "A" * 65, "X_Under", "Range",
                           "Accept-Encoding", "Upgrade", "Transfer-Encoding"])
        value = rng.choice(["abc", "", "a\tb", "line\nbreak", "\u00e9t\u00e9", "v" * 8193, "Bearer t0k3n",
                            "bytes=0-10"])
        entries[name] = value
    if rng.random() < 0.05:
        return "{" + ",".join('"X-%d":"v"' % i for i in range(rng.choice([32, 33]))) + "}"
    return json.dumps(entries, ensure_ascii=rng.random() < 0.5)


def files_script(s):
    sandbox_setup(s)
    s.add("new files")
    base = "https://files.test/"
    streams = 0
    for _ in range(rng.randint(3, 14)):
        r = rng.random()
        if r < 0.55:
            method = rng.choice(["read", "write", "write", "sha256", "copyAsset", "stat", "exists", "list", "list",
                                 "delete", "move", "copy", "makeDirectory", "open", "share", "isPackageInstalled",
                                 "importUri", "capture", "Read", ""])
            entries = {}
            if method in ("read", "sha256", "stat", "exists", "delete", "makeDirectory", "open", "Read"):
                entries["path"] = ("t", file_path() if method != "open" else
                                   rng.choice(["nope/never.bin", "", "../a", "/abs", "dir", "esc/x"]))
            elif method == "write":
                entries["path"] = ("t", file_path())
                data = rand_bytes(rng.choice([0, 1, 2, 3, 100, 70000]))
                text = base64.b64encode(data).decode()
                r2 = rng.random()
                if r2 < 0.08:
                    text = text.rstrip("=")
                elif r2 < 0.12:
                    text = text + "="
                elif r2 < 0.16:
                    text = "QR=="
                elif r2 < 0.2:
                    text = "a b="
                elif r2 < 0.205:
                    text = "A" * 1398105
                entries["data"] = ("t", text)
            elif method == "copyAsset":
                entries["assetPath"] = ("t", rng.choice(["logo.png", "sub/data.json", " logo.png ", "sub\\data.json",
                                                         "../outside/secret.txt", "/etc/hosts", "", "missing.png",
                                                         "away/secret.txt", "sub", "./logo.png"]))
                entries["path"] = ("t", file_path())
            elif method == "list":
                entries["path"] = ("t", rng.choice(["", " ", "dir", "dir/sub", "missing", "a.txt", "out", "inner"]))
            elif method in ("move", "copy"):
                entries["from"] = ("t", file_path())
                entries["to"] = ("t", file_path())
                if rng.random() < 0.5:
                    entries["overwrite"] = ("b", rng.randint(0, 1))
            if rng.random() < 0.08:
                entries.pop(rng.choice(list(entries)) if entries else "x", None)
            body = garbage() if rng.random() < 0.03 else wiremap(entries)
            s.call("files", method, body, 3000)
        elif r < 0.85:
            name = "dl%d.bin" % rng.randint(0, 3)
            url = base + name
            size = rng.choice([0, 5, 1000, 70000] * 8 + [250000])
            mode = rng.choice(["ok"] * 6 + ["fail", "bodyerr", "hang"])
            declared = rng.choice(["auto", "auto", None, size + 1, 10 ** 12])
            body = rand_bytes(size) if mode != "fail" else rng.choice([b"", b"Host not found"])
            status = rng.choice([200, 200, 200, 206, 404, 302])
            ctype = rng.choice([[], [("content-type", "Image/PNG; charset=x")], [("content-type", "text/plain")],
                                [("content-type", "bad")], [("content-type", "a/\"b")]])
            route(s, url, mode, status, declared, body, ctype)
            entries = {"url": ("t", rng.choice([url] * 6 + ["http://files.test/x", "https://u:p@files.test/x",
                                                            "ftp://files.test/x", "https://" + "a" * 2050, "nope"]))}
            entries["path"] = ("t", rng.choice(["got/%s" % name, "a.txt", "dir", "../x", "", "dl/%d.bin" % streams]))
            if rng.random() < 0.3:
                entries["maximumBytes"] = ("i", rng.choice([0, 1, 4, 1000, 268435456, 268435457]))
            if rng.random() < 0.3:
                entries["headers"] = ("t", headers_json("download"))
            hang = mode == "hang"
            if hang:
                entries["url"] = ("t", url)
                entries.pop("maximumBytes", None)
                entries.pop("headers", None)
            if rng.random() < 0.5:
                if hang:
                    entries["path"] = ("t", "got/%s" % name)
                s.call("files", "download", wiremap(entries), 0 if hang else 3000)
                if hang:
                    # The request reached the client and hangs: a reset stops it.
                    s.add("awaitactive")
                    s.add("reset files")
                    s.add("settle")
            else:
                streams += 1
                entries["path"] = ("t", "dl/%d.bin" % streams)
                s.call("files", "downloadStart", wiremap(entries), 3000)
                if hang:
                    s.add("awaitactive")
                    if rng.random() < 0.5:
                        s.call("files", "downloadCancel", wiremap({"subscription": ("i", streams)}), 1000)
                    else:
                        s.add("reset files")
                s.add("settle")
                for _ in range(rng.randint(1, 6)):
                    s.call("files", "downloadNext", wiremap({"subscription": ("i", rng.choice([streams, streams, 99]))}), 50)
        else:
            s.call("files", rng.choice(["downloadNext", "downloadCancel"]),
                   payload({"subscription": int_value([1, 2, 3])}), 50)
    s.add("reset files")
    s.add("settle")
    s.add("log")
    s.add("tree")


URLS = ["https://api.test/v1/items", "http://127.0.0.1:8080/y", "http://localhost/z", "http://example.com/plain",
        "https://[::1]:8443/v6", "https://API.test:443/Case", "http://a.localhost/q?x=1"]
BAD_URLS = ["", "api.test", "https://u:p@api.test/x", "ftp://api.test/", "https://bad host/", "https://api.test:99999/",
            "HTTPS://api.test/upper", "https://[::1/x", "https://\u00e9.test/", "https://api.test\\x"]


def http_body():
    r = rng.random()
    if r < 0.5:
        return rng.choice([b"", b'{"ok":true}', "caf\u00e9 \u4e2d".encode(), b"\xff\xfe broken \xe2\x82", b"x" * 5000])
    if r < 0.51:
        return b"y" * (900 * 1024 + 1)
    return rand_bytes(rng.choice([0, 10, 300]))


def response_headers():
    out = []
    for _ in range(rng.randint(0, 5)):
        out.append((rng.choice(["content-type", "set-cookie", "x-a", "etag", "x-b"]),
                    rng.choice(["v", "a=1", "", "text/plain; charset=utf-8", "z" * 100])))
    if rng.random() < 0.05:
        out.extend(("x-%d" % i, "v") for i in range(70))
    if rng.random() < 0.05:
        out.extend(("x-big%d" % i, "w" * 9000) for i in range(5))
    return out


def trace(entries, url):
    r = rng.random()
    if r < 0.15:
        entries["traceparent"] = ("t", rng.choice(["00-%s-%s-01" % ("ab" * 16, "cd" * 8),
                                                    "00-%s-%s-01" % ("0" * 32, "cd" * 8),
                                                    "01-%s-%s-01" % ("ab" * 16, "cd" * 8), "bad",
                                                    "00-%s-%s-01-x" % ("ab" * 16, "cd" * 8)]))
        if rng.random() < 0.9:
            entries["traceOrigin"] = ("t", rng.choice(["https://api.test", "https://[[::1]]:8443", "https://[::1]:8443",
                                                       "http://127.0.0.1:8080", "https://other.test"]))


def multipart_parts():
    if rng.random() < 0.08:
        return rng.choice(["", "[]", "{}", "[1]", json.dumps([{"name": "a", "type": 1, "value": "v"}] * 65)])
    parts = []
    for _ in range(rng.randint(1, 4)):
        if rng.random() < 0.5:
            part = {"name": rng.choice(["field", "na\"me", "", "x" * 257, "line\nx"]), "type": 1,
                    "value": rng.choice(["v", "", "caf\u00e9", "multi\r\nline"])}
        else:
            part = {"name": "file", "type": rng.choice([2, 2, 2, 3, "2"]),
                    "path": rng.choice(["up.bin", "up.bin", "a.txt", "missing.bin", "../x", "dir"])}
            if rng.random() < 0.4:
                part["filename"] = rng.choice(["up.bin", "", "a/b", "q\"uote.txt", "x" * 256, " "])
            if rng.random() < 0.4:
                part["mimeType"] = rng.choice(["image/png", "bad", "", "a/b c", "text/plain"])
        if rng.random() < 0.05:
            part.pop("name")
        parts.append(part)
    return json.dumps(parts, ensure_ascii=rng.random() < 0.5)


def http_script(s):
    s.add("writefile %s %s" % (hx(SANDBOX + "up.bin"), hx(rand_bytes(rng.choice([0, 10, 20000, 70000])))))
    s.add("writefile %s %s" % (hx(SANDBOX + "a.txt"), hx(b"hello")))
    s.add("new http %d" % rng.randint(0, 1))
    transfers = 0
    for url in URLS:
        if rng.random() < 0.7:
            route(s, url, rng.choice(["ok"] * 8 + ["fail", "bodyerr", "hang"]),
                  rng.choice([200, 201, 204, 301, 404, 500]), rng.choice(["auto", "auto", None, 921601, 3]),
                  http_body(), response_headers())
    for _ in range(rng.randint(2, 10)):
        r = rng.random()
        url = rng.choice(URLS) if rng.random() < 0.85 else rng.choice(BAD_URLS)
        if r < 0.5:
            method = rng.choice(["request", "request", "get", "upload", "Request"])
            entries = {"url": ("t", url)}
            if rng.random() < 0.05:
                entries.pop("url")
            if method == "request" and rng.random() < 0.95:
                entries["method"] = ("t", rng.choice(["GET", "POST", "PUT", "PATCH", "DELETE", "get", "HEAD"]))
            if rng.random() < 0.4 and method != "upload" or rng.random() < 0.05:
                entries["body"] = ("t", rng.choice(["", "{\"a\":1}", "caf\u00e9"] * 5 + ["b" * 1048577]))
            if rng.random() < 0.5:
                entries["headers"] = ("t", headers_json("http"))
            if rng.random() < 0.3:
                entries["timeoutMs"] = ("i", rng.choice([0, 999, 5000, 200000]))
            if method == "upload" and rng.random() < 0.9:
                entries["path"] = ("t", rng.choice(["up.bin", "up.bin", "missing.bin", "../x"]))
            trace(entries, url)
            hang = any(line.startswith("route %s hang" % hx(url)) or line.startswith("route %s sendhang" % hx(url))
                       for line in s.lines)
            s.call("http", method, garbage() if rng.random() < 0.03 else wiremap(entries), 0 if hang else 3000)
            if hang:
                s.add("awaitactive")
                s.add("reset http")
                s.add("settle")
        elif r < 0.8:
            entries = {"url": ("t", url)}
            if rng.random() < 0.8:
                entries["method"] = ("t", rng.choice(["POST", "PUT", "PATCH", "GET"]))
            kind = rng.choice([1, 1, 2, 3])
            if rng.random() < 0.8:
                entries["kind"] = ("i", kind)
            if kind == 1 or "kind" not in entries:
                if rng.random() < 0.95:
                    entries["parts"] = ("t", multipart_parts())
            else:
                if rng.random() < 0.9:
                    entries["path"] = ("t", rng.choice(["up.bin", "missing.bin"]))
            if rng.random() < 0.4:
                entries["headers"] = ("t", headers_json("transfer"))
            if rng.random() < 0.2:
                entries["timeoutMs"] = ("i", rng.choice([0, 30000, 700000]))
            trace(entries, url)
            hang = any(line.startswith("route %s hang" % hx(url)) for line in s.lines)
            s.call("http", "transferStart", wiremap(entries), 3000)
            transfers += 1
            if hang:
                s.add("awaitactive")
                if rng.random() < 0.5:
                    s.call("http", "transferCancel", wiremap({"transfer": ("i", transfers)}), 1000)
                else:
                    s.add("reset http")
            s.add("settle")
            for _ in range(rng.randint(1, 6)):
                s.call("http", "transferNext", wiremap({"transfer": ("i", rng.choice([transfers, transfers, 77]))}), 50)
        else:
            s.call("http", rng.choice(["transferNext", "transferCancel", "other"]),
                   payload({"transfer": int_value([1, 2])}), 50)
    s.add("reset http")
    s.add("settle")
    s.add("log")
    s.add("tree")


IMAGE_URLS = ["https://img.test/a.png", "https://img.test/b.jpg", "http://img.test/c.gif", "asset://logo.png",
              "ASSET://x", "https://u:p@img.test/d", "ftp://img.test/e", "", "https://img.test/" + "z" * 8200,
              "asset:/\u00e9"]


def image_script(s):
    s.add("new image")
    for url in IMAGE_URLS[:3]:
        if rng.random() < 0.8:
            route(s, url, rng.choice(["ok"] * 6 + ["fail", "bodyerr"]), rng.choice([200, 200, 404, 304]),
                  rng.choice(["auto", "auto", None, 67108865, 2]), rand_bytes(rng.choice([0, 30, 70000])))
    for _ in range(rng.randint(1, 5)):
        r = rng.random()
        if r < 0.5:
            urls = rng.sample(IMAGE_URLS, rng.randint(0, 5))
            if rng.random() < 0.05:
                urls = ["https://img.test/a.png"] * 101
            entries = {"urls": ("t", json.dumps(urls) if rng.random() < 0.92 else rng.choice(["", "{}", "[1,2]", "x"]))}
            if rng.random() < 0.4:
                keys = [rng.choice(["k1", "", " ", "k2"]) for _ in range(len(urls))]
                # Two images of one batch never share a cache file: their order is the pool's.
                entries["cacheKeys"] = ("t", json.dumps(keys))
            if rng.random() < 0.3:
                entries["priority"] = ("i", rng.choice([0, 1, 5, 9]))
            if rng.random() < 0.3:
                entries["headers"] = ("t", rng.choice(["Accept: image/webp", "X-A:1\nbad line\nHost:x", "Authorization: Bearer t"]))
            batch = urls
            effective = []
            for i, url in enumerate(batch):
                key = None
                if "cacheKeys" in entries:
                    keys = json.loads(entries["cacheKeys"][1])
                    key = keys[i] if i < len(keys) and keys[i].strip() else None
                effective.append(key or url)
            if len(set(effective)) != len(effective) and len(urls) != 101:
                entries.pop("cacheKeys", None)
                urls = list(dict.fromkeys(urls))
                entries["urls"] = ("t", json.dumps(urls))
            s.call("image", rng.choice(["prefetch"] * 9 + ["other"]), wiremap(entries), 3000)
        elif r < 0.8:
            s.add("fetch %s %s %s" % (hx(rng.choice(IMAGE_URLS)), hx(rng.choice(["", "k1", "key"])),
                                      hx(rng.choice(["", "Accept:image/png", "X:1\nY: 2 "]))))
        else:
            s.add("imghdr %s" % hx(rng.choice(["", "A:1", "A: 1 \nB:2", "Host:x\nConnection:y\nX-Ok:z",
                                                "Bad Name:1", "X:" + "v" * 4097, "X:\u0001", "nocolon",
                                                "\n".join("H%d:v" % i for i in range(40)), "X:\tt"])))
    s.add("reset image")
    s.add("settle")
    s.add("log")
    s.add("tree")


def net_helper_script(s):
    sandbox_setup(s)
    for _ in range(rng.randint(3, 12)):
        r = rng.random()
        if r < 0.2:
            s.add("url %s" % hx(rng.choice(URLS + BAD_URLS + [
                "https://[::ffff:1.2.3.4]/", "https://[1:2:3:4:5:6:7::]/", "https://[1:2:3:4:5:6:7:8::]/",
                "https://[::01.2.3.4]/", "https://[fe80::1%25eth0]/", "a+b.c-d://h_1.x:0/", "1a://h/",
                "https://h:/", "https://h:65535", "https://h:065535", "https://user@h/", "https://a@b@c/",
                "http://127.000.0.1/", "http://127.255.255.255/", "http://localhost.:1/", "https://[::1]x/",
                "https://[::1]:/", "http://[::1]/", "http://[0:0:0:0:0:0:0:1]/", "s://h?q#f", "s://h#f/x"])))
        elif r < 0.3:
            s.add("mime %s" % hx(rng.choice(["a.PNG", ".png", "png", "a.", "a.b.c.Json", "a.docx", "x.verylongext",
                                              "a.tar.gz", "", "caf\u00e9.Jpg", "a.YML"])))
        elif r < 0.37:
            s.add("exts %s" % hx(rng.choice(["image/*", "IMAGE/*", "*/*", "image/png", "audio/*", "text/html",
                                              "application/*", "x/*", "", "image/"])))
        elif r < 0.6:
            s.add("%s %s" % (rng.choice(["resolve", "resolve", "uri"]), hx(rng.choice(
                FILE_NAMES + BAD_PATHS + ["pam-file:///a.txt", "PAM-FILE:///dir/x.json", "pam-file://host/a",
                                          "pam-file:///a%2Fb", "pam-file:///caf%C3%A9.txt", "pam-file:///%zz",
                                          "pam-file:///%+f", "pam-file:///a?x", "pam-file:///", "pam-file:///%",
                                          "pam-file:///%C3", "pam-file:///out/secret.txt", "pam-file:///esc"]))))
        elif r < 0.72:
            entries = {}
            if rng.random() < 0.5:
                entries["type"] = ("i", rng.choice([1, 2, 3, 4, 5, 9]))
            if rng.random() < 0.4:
                entries["mimeType"] = ("t", rng.choice(["image/png", "image/*", "*/*", "bad", "a/b c", "", "IMAGE/JPEG"]))
            if rng.random() < 0.4:
                entries["maximumBytes"] = ("i", rng.choice([0, 1, 1048576, 8589934592, 8589934593, 300000000]))
            if rng.random() < 0.4:
                entries["limit"] = ("i", rng.choice([0, 1, 2, 51, -5]))
            s.add("pick %s" % hx(wiremap(entries)))
        elif r < 0.86:
            s.add("writefile %s %s" % (hx("picked/My File (1).png"), hx(rand_bytes(rng.choice([0, 10, 2000])))))
            s.add("import %d %s" % (rng.choice([1, 10, 2000, 1048576]),
                                    hx(rng.choice(["picked/My File (1).png", "picked", "missing.png",
                                                   "assets/logo.png"]))))
        else:
            for i in range(3):
                s.add("writefile %s %s" % (hx("sel/f%d.txt" % i), hx(rand_bytes(rng.choice([0, 100, 3000])))))
            entries = {}
            if rng.random() < 0.6:
                entries["maximumBytes"] = ("i", rng.choice([1, 150, 268435456]))
            if rng.random() < 0.5:
                entries["limit"] = ("i", rng.choice([1, 2, 3]))
            sources = rng.sample(["sel/f0.txt", "sel/f1.txt", "sel/f2.txt", "missing.txt", "sel"], rng.randint(0, 4))
            s.add("importsel %s %s" % (hx(wiremap(entries)), " ".join(hx(src) for src in sources)))
    s.add("tree")


FAMILIES = [timers_script, storage_script, device_script, permissions_script, linking_script, cache_script,
            background_script, watch_script, i18n_script, helper_script, files_script, http_script, image_script,
            net_helper_script]

out = []
# Every locale the catalogue ships (and the tags that fall back to English),
# once per seed, before the random cases.
out.append("case i18n-all")
for tag in LOCALES:
    out.append("i18n %s" % hx(tag))
for env in [("LANG", "pt_BR.UTF-8"), ("LANG", "es_MX"), ("LANG", "en_US.UTF-8"), ("LANG", "C")]:
    out.append("setenv %s %s" % (env[0], hx(env[1])))
    out.append("i18n %s" % hx(""))
    out.append("locale")
out.append("setenv LANG %s" % hx("pt_BR.UTF-8"))
out.append("end")
for n in range(count):
    s = Script()
    family = FAMILIES[n % len(FAMILIES)] if n < len(FAMILIES) else rng.choice(FAMILIES)
    family(s)
    if rng.random() < 0.15:
        rng.choice(FAMILIES)(s)
    out.append("case %d" % n)
    out.extend(s.lines)
    out.append("end")
sys.stdout.write("\n".join(out) + "\n")
