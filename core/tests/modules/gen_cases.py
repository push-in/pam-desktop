#!/usr/bin/env python3
"""Seeded cases for the stage 5h parity check (core/tests/modules).

Usage: python3 gen_cases.py <seed> <count> > cases.txt

Each case is a script of module calls (timers, storage, device,
permissions, linking, cache, background, toast), i18n catalogue dumps,
long-poll channel sequences and helper calls; recorder/ (Rust) and
driver.c (C) print the same lines for it. Strings travel as `x<hex>`.
Timing is kept unambiguous: a call either answers at once, or its wait
covers the answer, or its delay outlives the case."""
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
            if rng.random() < 0.05:
                body = garbage()
            else:
                body = wiremap(entries)
            # A short delay is answered within the wait.
            s.call("timers", method, body, 2000 if short else 0)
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


FAMILIES = [timers_script, storage_script, device_script, permissions_script, linking_script, cache_script,
            background_script, watch_script, i18n_script, helper_script]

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
