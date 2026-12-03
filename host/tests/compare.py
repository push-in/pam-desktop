#!/usr/bin/env python3
"""Fixture comparison: runs the Rust recorder (host/rust-recorder, built
from the Rust host's sources) and the C recorder (host/build/recorder) on
the same generated cases and compares their answers line by line.

    python3 tests/compare.py RUST_RECORDER C_RECORDER WORK_DIR [only...]

Prints one line per command: passed/total and the first divergence."""
import base64
import re
import gzip
import hashlib
import io
import json
import os
import random
import shutil
import struct
import subprocess
import sys
import socket
import tarfile
import threading

RUST, C, WORK = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2]), os.path.abspath(sys.argv[3])
ONLY = set(sys.argv[4:])
rng = random.Random(20261202)
results = []


def run(binary, arguments, lines, cwd=None):
    text = "".join(line + "\n" for line in lines)
    done = subprocess.run([binary, *arguments], input=text.encode(), capture_output=True, cwd=cwd, timeout=1800)
    if done.returncode != 0:
        raise SystemExit(f"{binary} {arguments} failed: {done.stderr.decode(errors='replace')[:2000]}")
    return done.stdout.decode(errors="replace").splitlines()


def compare(name, arguments, lines, rust_arguments=None, c_arguments=None, post=None):
    if ONLY and name.split(":")[0] not in ONLY:
        return
    rust = run(RUST, rust_arguments or arguments, lines)
    c = run(C, c_arguments or arguments, lines)
    if post:
        rust, c = post(rust, c)
    total = max(len(rust), len(c), len(lines))
    passed = sum(1 for index in range(total)
                 if index < len(rust) and index < len(c) and rust[index] == c[index])
    first = None
    for index in range(total):
        r = rust[index] if index < len(rust) else "<missing>"
        k = c[index] if index < len(c) else "<missing>"
        if r != k:
            case = lines[index] if index < len(lines) else ""
            shown = f"case {index}: {case[:160]}\n    rust: {r[:300]}\n    c:    {k[:300]}"
            if os.environ.get("COMPARE_ALL"):
                print("  divergence " + shown, flush=True)
            if first is None:
                first = shown
            if not os.environ.get("COMPARE_ALL"):
                break
    results.append((name, passed, total, first))
    print(f"{name}: {passed}/{total}" + (f"\n  first divergence {first}" if first else ""), flush=True)


def hexs(data):
    if isinstance(data, str):
        data = data.encode()
    return data.hex()


# ---- JSON ---------------------------------------------------------------------------------------

def mutate(text, count):
    data = bytearray(text.encode() if isinstance(text, str) else text)
    out = []
    alphabet = b'{}[]:,"\\ 0123456789-+.eEtrufalsn\t\n\x00\xff\xc3\xa9u'
    for _ in range(count):
        copy = bytearray(data)
        for _ in range(rng.randint(1, 3)):
            choice = rng.random()
            if not copy:
                copy = bytearray(b"{")
            at = rng.randrange(len(copy) + 1)
            if choice < 0.35 and at < len(copy):
                copy[at] = rng.choice(alphabet)
            elif choice < 0.6:
                copy[at:at] = bytes([rng.choice(alphabet)])
            elif choice < 0.85 and at < len(copy):
                del copy[at]
            else:
                copy = copy[:at]
        out.append(bytes(copy))
    return out


VALUES = [
    '{}', '[]', 'null', 'true', 'false', '0', '-0', '1', '-1', '1.5', '-1.5e10', '1e400', '-1e400', '1e-400',
    '18446744073709551615', '18446744073709551616', '-9223372036854775808', '-9223372036854775809',
    '0.1', '123456789012345678901234567890', '1.7976931348623157e308', '5e-324', '2.2250738585072014e-308',
    '"a"', '"\\u00e9\\ud83d\\ude00"', '"\\ud800"', '"\\udc00x"', '"\\x"', '"tab\there"', '"é"',
    '{"b":1,"a":2,"b":3}', '{"a":[1,2,{"c":null}],"z":{"y":"x"}}', ' { "a" : 1 } ', '[1,]', '{"a":1,}',
    '[1 2]', '{"a" 1}', '{1:2}', '01', '1.', '.5', '-', '1e', '1e+', 'nul', 'tru', '"abc', '[', '{', '{"a":',
    '[1]x', '"\\u12"', '"\\u123g"', '1.0', '100e-2', '0.000001', '1e21', '1e20', '123456789e-30',
    '[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]',
    '[' * 130 + ']' * 130, '{"a":' * 129 + '1' + '}' * 129, '﻿{}', '"\x01"', '"\x7f"',
    '{"\\u0000":1}', '[1e999999999999999999]', '[-0.0]', '[0e0]', '[1E2]', '[1e-2]', '"' + 'x' * 300 + '"',
]


def json_cases():
    cases = [hexs(v) for v in VALUES]
    for value in VALUES[:40]:
        cases += [m.hex() for m in mutate(value, 12)]
    for _ in range(1500):
        number = rng.choice([
            str(rng.randint(-10**20, 10**20)),
            repr(rng.uniform(-1e6, 1e6)),
            f"{rng.randint(1, 9)}.{rng.randint(0, 10**18)}e{rng.randint(-330, 330)}",
            f"{rng.random()}e{rng.randint(-20, 20)}",
            "0." + "".join(rng.choice("0123456789") for _ in range(rng.randint(1, 40))),
        ])
        cases.append(hexs(f"[{number}]"))
    return cases


def release(**changes):
    document = {
        "schemaVersion": 1, "applicationId": "dev.pam.example", "channel": "stable", "version": "1.2.0",
        "publishedAt": "2026-11-30T12:00:00Z", "notesUrl": "https://updates.example.test/notes/1.2.0",
        "artifacts": [{"platform": 1, "architecture": "x86_64", "kind": 1,
                       "url": "https://updates.example.test/app-1.2.0.tar.gz", "bytes": 1024,
                       "sha256": "ab" * 32}],
        "expiresAtUnix": 1900000000,
    }
    for key, value in changes.items():
        if value is ...:
            document.pop(key, None)
        else:
            document[key] = value
    return document


def release_cases():
    docs = [release(), release(notesUrl=...), release(expiresAtUnix=...), release(notesUrl=None),
            release(expiresAtUnix=None), release(extra=1), release(schemaVersion=70000), release(schemaVersion=-1),
            release(schemaVersion=1.5), release(schemaVersion="1"), release(version=...), release(artifacts=[]),
            release(artifacts={}), release(artifacts=[{"platform": 4}]), release(artifacts=[[1, "x", 1, "u", 2, "h"]]),
            release(artifacts=[[1, "x", 1, "u", 2]]), release(artifacts=[[1, "x", 1, "u", 2, "h", 7]]),
            release(artifacts=[{"platform": 1, "architecture": "x", "kind": 3, "url": "u", "bytes": 1, "sha256": "h"}]),
            release(artifacts=[{"platform": 1, "architecture": "x", "kind": 1, "url": "u", "bytes": -1, "sha256": "h"}]),
            release(artifacts=[{"platform": 1, "architecture": "x", "kind": 1, "url": "u", "bytes": 1, "sha256": "h",
                                "extra": True}]),
            release(channel=5), release(applicationId=None), release(publishedAt=[]),
            ]
    texts = [json.dumps(d, separators=(",", ":")) for d in docs]
    texts += [json.dumps(d, indent=2) for d in docs[:5]]
    texts += [
        '[1,"dev.pam.example","stable","1.2.0","t",null,[],5]',
        '[1,"dev.pam.example","stable","1.2.0","t"]',
        '[1,"dev.pam.example","stable","1.2.0","t",null,[],5,9]',
        '{"schemaVersion":1,"schemaVersion":1}', '{"a":1}', '[]', '{}', '5', 'null',
        '{"schemaVersion":1,"applicationId":"a","channel":"c","version":"1","publishedAt":"p","artifacts":[]}',
        '{"schemaVersion":1,"applicationId":"a","channel":"c","version":"1","publishedAt":"p","artifacts":[],"x":1}',
        '{"schemaVersion":1,"applicationId":"a","channel":"c","version":"1","publishedAt":"p","artifacts":[]} x',
        '{"schemaVersion":1,"applicationId":"a" , "channel":"c","version":"1","publishedAt":"p","artifacts":[ ] }',
        '{"schemaVersion":256}', '{"schemaVersion":65536}', '{"schemaVersion":1e2}', '{"notesUrl":5}',
        '{"schemaVersion":' + "[" * 300 + "]" * 300 + '}', '{"schemaVersion":[1,]}', '{"version":{"a":1,}}',
        '{"version":["\\ud800",1e400]}', '{"schemaVersion":' + "[" * 400 + '}', '{"artifacts":[{"url":[[[1 2]]]}]}',
        '{"schemaVersion":1,"artifacts":[[1,"x",1,"u",2,"h"],' + "[" * 300 + ']}', '{"notesUrl":"\\ud800"}',
        '{"applicationId":' + '{"a":' * 200 + '1' + '}' * 200 + '}',
    ]
    cases = [hexs(t) for t in texts]
    for text in texts[:10]:
        cases += [m.hex() for m in mutate(text, 25)]
    return cases


def signed_cases(releases):
    cases = []
    for text in releases:
        cases.append(hexs('{"release":' + bytes.fromhex(text).decode(errors="replace") + ',"signature":"' + "00" * 64 + '"}'))
    cases += [hexs(t) for t in ['{"release":{},"signature":"x"}', '{"signature":"x"}', '{"release":5}',
                                '["x","y"]', '{"release":null,"signature":"s","more":1}']]
    return cases


def transaction_cases():
    texts = ['{"schemaVersion":1,"archiveSha256":"' + "ab" * 32 + '"}', '{"schemaVersion":1}',
             '{"archiveSha256":"x","schemaVersion":2}', '[1,"x"]', '[1]', '[1,"x",2]', '{"schemaVersion":300}',
             '{"schemaVersion":1,"archiveSha256":"x","extra":0}', '{"schemaVersion":-1,"archiveSha256":"x"}',
             '{"schemaVersion":"1","archiveSha256":"x"}', '{"schemaVersion":1,"archiveSha256":5}',
             '{"schemaVersion":1,"schemaVersion":1,"archiveSha256":"x"}', '']
    cases = [hexs(t) for t in texts]
    for text in texts[:3]:
        cases += [m.hex() for m in mutate(text, 30)]
    return cases


# ---- floats and WireMap ------------------------------------------------------------------------

def float_cases():
    special = [0.0, -0.0, 1.0, 0.1, 1e15, 1e16, 1e-5, 1e-6, 1e-7, 123456789.0, 1.5e300, 5e-324,
               1.7976931348623157e308, 2.2250738585072014e-308, float("nan"), float("inf"), -float("inf"),
               9007199254740993.0, 0.3, 2.0 ** 63, 1e21, 1e22, 1e23, 4.35, 100.0, 1e-4]
    cases = [struct.pack(">d", v).hex() for v in special]
    cases += [f"{rng.getrandbits(64):016x}" for _ in range(20000)]
    cases += [struct.pack(">d", rng.uniform(-1e6, 1e6)).hex() for _ in range(5000)]
    cases += [struct.pack(">d", float(rng.randint(-10**17, 10**17))).hex() for _ in range(2000)]
    return cases


def wire(entries):
    out = bytearray(struct.pack("<H", len(entries)))
    for key, tag, value in entries:
        raw = key.encode() if isinstance(key, str) else key
        out += struct.pack("<H", len(raw)) + raw + bytes([tag])
        if tag in (1, 5):
            data = value.encode() if isinstance(value, str) else value
            out += struct.pack("<I", len(data)) + data
        elif tag == 2:
            out += struct.pack("<q", value)
        elif tag == 3:
            out += struct.pack("<d", value)
        elif tag == 4:
            out += bytes([value])
    return bytes(out)


def wiremap_cases():
    keys = ["a", "b", "flag", "n", "x", "", "é", "a b", "\x00", "zz"]
    cases = []
    for _ in range(3000):
        entries = []
        for _ in range(rng.randint(0, 6)):
            tag = rng.choice([1, 2, 3, 4, 5, 6, 0])
            value = {1: rng.choice(["", "texto", "é ", "\x00z"]), 2: rng.choice([0, 1, -1, 2**63 - 1, -2**63]),
                     3: rng.choice([0.0, 1.9, -2.5, 1e300, float("nan"), float("inf"), 9.3e18, -9.3e18]),
                     4: rng.choice([0, 1, 2, 255]), 5: b"\x00\xff", 6: None, 0: None}[tag]
            entries.append((rng.choice(keys), tag, value))
        if rng.random() < 0.7:
            entries.sort(key=lambda e: e[0].encode())
        data = wire(entries)
        if rng.random() < 0.2 and data:
            data = data[:rng.randrange(len(data))]
        if rng.random() < 0.1:
            data += b"\x00"
        if rng.random() < 0.05:
            data = data[:2] + b"\xff" + data[3:]
        cases.append(data.hex())
    cases.append(wire([("a", 1, b"\xff\xfe")]).hex())
    cases.append((b"\x01\x00\x01\x00a\x01" + struct.pack("<I", 2 ** 31) + b"x").hex())
    cases.append("")
    return cases


# ---- module traces ------------------------------------------------------------------------------

def call(method, entries):
    return f"{method} {wire(entries).hex()}"


def sqlite_trace():
    def q(method, sql, arguments="[]", database="main"):
        entries = []
        if database is not None:
            entries.append(("arguments", 1, arguments) if arguments is not None else None)
        entries = [("arguments", 1, arguments)] if arguments is not None else []
        if database is not None:
            entries.append(("database", 1, database))
        if sql is not None:
            entries.append(("sql", 1, sql))
        entries.sort(key=lambda e: e[0])
        return call(method, entries)

    lines = [
        q("execute", "CREATE TABLE notes (id INTEGER PRIMARY KEY, title TEXT NOT NULL, body BLOB, score REAL, ok INTEGER)"),
        q("execute", "INSERT INTO notes (title, body, score, ok) VALUES (?, ?, ?, ?)", '["olá", null, 1.5, true]'),
        q("execute", "INSERT INTO notes (title, score) VALUES (?1, ?2)", '["b", 1e300]'),
        q("execute", "INSERT INTO notes (title, score) VALUES (:t, :s)", '{"t":"c","s":2}'),
        q("query", "SELECT * FROM notes ORDER BY id"),
        q("query", "SELECT id, id, title AS id FROM notes"),
        q("query", "SELECT 1.0, 0.1, -0.0, 1e16, 1e-7, 9007199254740993, x'00ff', NULL, 'é'"),
        q("query", "SELECT CAST(x'ff' AS TEXT), zeroblob(3), 1/0.0, -1/0.0"),
        q("query", "SELECT ?", '[18446744073709551615]'),
        q("query", "SELECT ?", '[-9223372036854775808]'),
        q("query", "SELECT ?", '[[1]]'), q("query", "SELECT ?", '[{"a":1}]'), q("query", "SELECT ?, ?", '[1]'),
        q("query", "SELECT ?", '[1, 2]'), q("query", "SELECT ?", "not json"), q("query", "SELECT ?", "{}"),
        q("query", "SELECT ?", '{"a":1}'), q("query", "SELECT :a", '{"a":1}'), q("query", "SELECT :a", '{":a":1}'),
        q("query", "SELECT * FROM missing"), q("query", "SELEC 1"), q("query", "SELECT 1; SELECT 2"),
        q("query", "SELECT 1;"), q("query", "  "), q("query", ""), q("query", "SELECT 1", None),
        q("query", None), q("query", "SELECT 1", "[]", None), q("query", "SELECT 1", "[]", "../x"),
        q("query", "SELECT 1", "[]", "a" * 65), q("query", "SELECT 1", "[]", "ok_name-1"),
        q("execute", "INSERT INTO notes (title) VALUES (NULL)"), q("execute", "INSERT INTO notes (id, title) VALUES (1, 'x')"),
        q("execute", "CREATE TABLE child (id INTEGER PRIMARY KEY, note INTEGER REFERENCES notes(id))"),
        q("execute", "INSERT INTO child (note) VALUES (999)"),
        q("executeMany", "INSERT INTO notes (title) VALUES (?)", '[["a"],["b"],["c"]]'),
        q("executeMany", "INSERT INTO notes (title) VALUES (?)", '[]'),
        q("executeMany", "INSERT INTO notes (title) VALUES (?)", '[["a"],[null]]'),
        q("executeMany", "INSERT INTO notes (title) VALUES (?)", '[1]'),
        q("transaction", "", '[{"sql":"INSERT INTO notes (title) VALUES (?)","arguments":["t1"]},{"sql":"UPDATE notes SET score = 3"}]'),
        q("transaction", "", '[{"sql":"INSERT INTO notes (title) VALUES (?)","argumentSets":[["s1"],["s2"]]}]'),
        q("transaction", "", '[{"sql":"INSERT INTO notes (title) VALUES (?)","arguments":["ok"]},{"sql":"INSERT INTO nope VALUES (1)"}]'),
        q("transaction", "", '[]'), q("transaction", "", '[{"sql":""}]'), q("transaction", "", '[{"arguments":[]}]'),
        q("transaction", "", '{"sql":"x"}'),
        q("transactionIf", "SELECT COUNT(*) > 0 FROM notes", '{"guardArguments":[],"statements":[{"sql":"DELETE FROM child"}]}'),
        q("transactionIf", "SELECT 0", '{"guardArguments":[],"statements":[{"sql":"DELETE FROM notes"}]}'),
        q("transactionIf", "SELECT 2", '{"guardArguments":[],"statements":[{"sql":"DELETE FROM notes"}]}'),
        q("transactionIf", "SELECT 1, 2", '{"guardArguments":[],"statements":[{"sql":"DELETE FROM notes"}]}'),
        q("transactionIf", "DELETE FROM notes", '{"guardArguments":[],"statements":[{"sql":"DELETE FROM notes"}]}'),
        q("transactionIf", "SELECT 1 FROM notes", '{"guardArguments":[],"statements":[{"sql":"SELECT 1"}]}'),
        q("transactionIf", "SELECT 1 WHERE 0", '{"guardArguments":[],"statements":[{"sql":"SELECT 1"}]}'),
        q("transactionIf", "SELECT ?", '{"guardArguments":[1],"statements":[{"sql":"UPDATE notes SET ok = 1"}]}'),
        q("transactionIf", "SELECT 1", '{"statements":[]}'), q("transactionIf", "SELECT 1", '{"guardArguments":[]}'),
        q("transactionIf", "SELECT 1", '[]'),
        q("query", "SELECT title, score, ok FROM notes ORDER BY id"),
        q("query", "PRAGMA journal_mode"), q("query", "PRAGMA foreign_keys"), q("query", "PRAGMA synchronous"),
        q("query", "PRAGMA temp_store"), q("query", "SELECT sqlite_version() IS NOT NULL"),
        q("other", "SELECT 1"), q("query", "SELECT 1", "[]", "second"),
        q("execute", "CREATE TABLE big (v TEXT)"), q("execute", "INSERT INTO big VALUES (?)", json.dumps(["x" * 100000])),
        q("query", "WITH RECURSIVE c(n) AS (SELECT 1 UNION ALL SELECT n+1 FROM c WHERE n < 2000) SELECT n, 'row' FROM c"),
        q("query", "SELECT v || v || v || v || v || v || v || v || v || v || v || v FROM big"),
        q("query", "SELECT json_object('a', 1), fts5_source_id() IS NOT NULL"),
        "execute 00", "query ffff", "execute ",
    ]
    for _ in range(200):
        a, b = rng.choice(["1", "'x'", "NULL", "2.5", "x'01'", "?"]), rng.choice(["+", "||", "=", "<", "AND"])
        lines.append(q("query", f"SELECT {a} {b} {rng.choice(['1', '?', 'NULL'])}", rng.choice(["[]", "[1]", "[1,2]", '["s"]'])))
    return lines


def secure_trace():
    def c(method, **fields):
        return call(method, sorted([(k, 1, v) for k, v in fields.items()], key=lambda e: e[0]))

    lines = [c("get", key="missing"), c("set", key="token", value="abc"), c("get", key="token"),
             c("set", key="long", value="x" * 5000), c("get", key="long"), c("set", key="empty", value=""),
             c("get", key="empty"), c("set", key="é ☃", value="valor ☃"), c("get", key="é ☃"),
             c("delete", key="token"), c("get", key="token"), c("delete", key="never"), c("get", key=""),
             c("set", key="", value="v"), c("set", key="k"), c("get"), c("unknown", key="k"),
             c("set", key="k" * 300, value="v"), c("get", key="k" * 300), c("set", key="v1024", value="y" * 1024),
             c("get", key="v1024"), c("set", key="v1025", value="y" * 1025), c("get", key="v1025"),
             c("set", key="big", value="z" * 70000), "get 0000", "get ff", c("set", key="long", value="short"),
             c("get", key="long"), c("set", key="nul\x00key", value="a\x00b"), c("get", key="nul\x00key"),
             c("get", key="nul"), c("set", key="\x00", value="\x00" * 1500), c("get", key="\x00"),
             c("delete", key="nul\x00key"), c("get", key="nul\x00key"), c("set", key="z", value="\x00" * 1024),
             c("get", key="z"), c("delete", key="\x00"), c("get", key="\x00")]
    for index in range(40):
        key = f"key-{rng.randint(0, 9)}"
        method = rng.choice(["get", "set", "delete"])
        lines.append(c(method, key=key, value="v" * rng.choice([0, 1, 1000, 1500])) if method == "set" else c(method, key=key))
    return lines


# ---- updater, bundles, archives ----------------------------------------------------------------

def version_cases():
    parts = ["0", "1", "2", "10", "01", "+1", "a", "", "1-alpha", "1-alpha.1", "1-beta", "1-1", "1-01", "1.0-rc.1",
             "1.0.0", "1.0", "1.0.0+build", "1.0.0-rc.1+b", "2.0.0-x.7.z.92", "18446744073709551616", "1.-1", "1..2"]
    return [f"{rng.choice(parts)} {rng.choice(parts)}" for _ in range(3000)]


def sign(seed, payload):
    out = run(C, ["sign"], [f"{seed} {payload.hex()}"])[0].split(" ")
    return out[0], out[1]


def feed_cases():
    seed = "07" * 32
    base = release()
    payload = json.dumps(base, separators=(",", ":")).encode()
    public, signature = sign(seed, payload)
    cases = []

    def signed(document, signature_hex):
        return hexs('{"release":' + json.dumps(document, separators=(",", ":")) + ',"signature":"' + signature_hex + '"}')

    cases.append(signed(base, signature))
    cases.append(signed(base, signature[:-2] + "00"))
    cases.append(signed(base, signature.upper()))
    cases.append(signed(base, signature[:10]))
    cases.append(signed(dict(base, version="1.2.1"), signature))
    reordered = dict(reversed(list(base.items())))
    cases.append(signed(reordered, signature))
    pretty = '{"release": ' + json.dumps(base, indent=1) + ', "signature": "' + signature + '"}'
    cases.append(hexs(pretty))
    variants = [release(schemaVersion=2), release(applicationId="bad id"), release(channel="Stable"),
                release(version="v1"), release(publishedAt=""), release(publishedAt="x" * 65),
                release(notesUrl="http://example.test/n"), release(notesUrl="https://user@example.test/"),
                release(artifacts=[]), release(expiresAtUnix=0),
                release(artifacts=[dict(base["artifacts"][0], bytes=0)]),
                release(artifacts=[dict(base["artifacts"][0], sha256="AB" * 32)]),
                release(artifacts=[dict(base["artifacts"][0], url="ftp://x/y")]),
                release(artifacts=[dict(base["artifacts"][0], url="http://127.0.0.1:8080/a")]),
                release(artifacts=[dict(base["artifacts"][0], architecture="")]),
                release(artifacts=[base["artifacts"][0], base["artifacts"][0]]),
                release(artifacts=[base["artifacts"][0], dict(base["artifacts"][0], kind=2)])]
    for document in variants:
        data = json.dumps(document, separators=(",", ":")).encode()
        _, good = sign(seed, data)
        cases.append(signed(document, good))
    cases.append(signed(base, "00" * 64))
    cases.append(signed(base, "ff" * 64))
    # small-order and non-canonical keys exercise verify_strict
    return public, cases, [("00" * 32), ("01" + "00" * 31), ("ec" + "ff" * 30 + "7f"), "zz" * 32, "ab"]


def freshness_cases(directories):
    """The same cases and the same pre-written watermarks in each directory."""
    lines = []
    for directory in directories:
        os.makedirs(directory, exist_ok=True)
    for index in range(60):
        document = release(version=rng.choice(["1.0.0", "1.2.0", "1.10.0", "2.0.0-rc.1", "2.0.0"]),
                           channel=rng.choice(["stable", "beta"]),
                           expiresAtUnix=rng.choice([..., 1000, 2000, 1999]))
        name = f"w{index % 6}"
        if rng.random() < 0.15:
            contents = rng.choice([b"stable\n1.5.0\n", b"beta\n9.0.0", b"stable\nv1\n", b"\xff\n1.0.0\n",
                                   b"stable", b"stable\n1.2.0\n \t\n"])
            # written before the run: the first case of each file sees it
            for directory in directories:
                path = os.path.join(directory, name)
                if not os.path.exists(path):
                    with open(path, "wb") as handle:
                        handle.write(contents)
        lines.append(hexs(json.dumps(document)) + " " + ("{DIR}/" + name if rng.random() < 0.9 else "-"))
    return lines


def tar_bytes(members, gnu=False, pax=False):
    buffer = io.BytesIO()
    fmt = tarfile.PAX_FORMAT if pax else tarfile.GNU_FORMAT if gnu else tarfile.USTAR_FORMAT
    with tarfile.open(fileobj=buffer, mode="w", format=fmt) as archive:
        for member in members:
            info = tarfile.TarInfo(member["name"])
            info.type = member.get("type", tarfile.REGTYPE)
            info.mode = member.get("mode", 0o644)
            info.mtime = member.get("mtime", 1700000000)
            info.linkname = member.get("link", "")
            data = member.get("data", b"")
            info.size = len(data) if info.type == tarfile.REGTYPE else 0
            archive.addfile(info, io.BytesIO(data) if info.type == tarfile.REGTYPE else None)
    return buffer.getvalue()


def archives(directory):
    os.makedirs(directory, exist_ok=True)
    F, D, S, L = tarfile.REGTYPE, tarfile.DIRTYPE, tarfile.SYMTYPE, tarfile.LNKTYPE
    sets = [
        [dict(name="app", type=D, mode=0o755), dict(name="app/a.txt", data=b"hello"),
         dict(name="app/bin", type=D), dict(name="app/bin/run", data=b"#!/bin/sh\n", mode=0o4755),
         dict(name="app/link", type=S, link="a.txt"), dict(name="app/bin/up", type=S, link="../a.txt")],
        [dict(name="app/a", data=b"x"), dict(name="../evil", data=b"x")],
        [dict(name="/abs", data=b"x")],
        [dict(name="./app/a", data=b"x")],
        [dict(name="app/./b", data=b"x")],
        [dict(name="app/l", type=S, link="../../out")],
        [dict(name="app/l", type=S, link="/etc/passwd")],
        [dict(name="app/l", type=S, link="")],
        [dict(name="app/h", type=L, link="app/a")],
        [dict(name="app/fifo", type=tarfile.FIFOTYPE)],
        [dict(name="app/" + "d" * 120 + "/f", data=b"long")],
        [dict(name="app/" + "n" * 200, data=b"long name")],
        [dict(name="app/x", data=b"1"), dict(name="app/x", data=b"2")],
        [dict(name="app/dir", type=D), dict(name="app/dir", type=D, mode=0o700)],
        [dict(name="app/f", data=b"z", mtime=0)],
        [dict(name="app/l", type=S, link="x"), dict(name="app/l/y", data=b"through link")],
        [],
        [dict(name="one", data=b"1"), dict(name="two", data=b"2")],
        [dict(name="app/", type=D), dict(name="app/é", data=b"utf8")],
        [dict(name="app/big", data=os.urandom(300000))],
    ]
    files = []
    for index, members in enumerate(sets):
        for variant, (gnu, pax) in enumerate([(False, False), (True, False), (False, True)]):
            try:
                raw = tar_bytes(members, gnu=gnu, pax=pax)
            except ValueError:
                continue
            path = os.path.join(directory, f"a{index}-{variant}.tar.gz")
            with open(path, "wb") as handle:
                handle.write(gzip.compress(raw, mtime=0))
            files.append(path)
    base = tar_bytes(sets[0])
    corruptions = [base[:100], base[:700], base[:-1024], base[:148] + b"0000000\x00" + base[156:],
                   base[:124] + b"77777777777\x00" + base[136:], base[:124] + b"zzzzzzzzzzz\x00" + base[136:],
                   base + b"trailing garbage", b"\x00" * 1024 + base]
    for index, raw in enumerate(corruptions):
        path = os.path.join(directory, f"c{index}.tar.gz")
        with open(path, "wb") as handle:
            handle.write(gzip.compress(raw, mtime=0))
        files.append(path)
    compressed = gzip.compress(base, mtime=0)
    flagged = bytearray(compressed)
    flagged[3] |= 0x20
    named = gzip.compress(base, mtime=0)
    named = named[:3] + b"\x08" + named[4:10] + b"name\x00" + named[10:]
    crc = bytearray(compressed)
    crc[-8] ^= 0xff
    for index, raw in enumerate([compressed[:20], compressed[:-8], b"not gzip at all", b"", b"plain", b"\x1f\x8b",
                                 bytes(flagged), named, named[:13], bytes(crc), compressed[:-3],
                                 compressed[:2] + b"\x07" + compressed[3:],
                                 compressed[:30] + bytes([compressed[30] ^ 0xff]) + compressed[31:],
                                 compressed + gzip.compress(b"second member")]):
        path = os.path.join(directory, f"g{index}.tar.gz")
        with open(path, "wb") as handle:
            handle.write(raw)
        files.append(path)
    return files


NOW = None


def stamp(value):
    """Times set during a run (markers, copies) differ by the clock, not by behaviour."""
    return "now" if NOW is not None and value >= NOW else str(int(value))


def tree(root):
    """A listing of a directory: kind, mode bits, size, link target, content digest."""
    import hashlib
    rows = []
    for current, directories, files in os.walk(root):
        directories.sort()
        for name in sorted(directories + files):
            path = os.path.join(current, name)
            status = os.lstat(path)
            relative = os.path.relpath(path, root)
            if os.path.islink(path):
                rows.append(f"l {relative} -> {os.readlink(path)} {stamp(status.st_mtime)}")
            elif os.path.isdir(path):
                rows.append(f"d {relative} {oct(status.st_mode & 0o7777)}")
            else:
                with open(path, "rb") as handle:
                    digest = hashlib.sha256(handle.read()).hexdigest()[:16]
                rows.append(f"f {relative} {oct(status.st_mode & 0o7777)} {status.st_size} {stamp(status.st_mtime)} {digest}")
    return ";".join(rows)


def extract_compare(name, command, files, extra=None):
    if ONLY and name not in ONLY:
        return
    lines_rust, lines_c = [], []
    for index, path in enumerate(files):
        suffix = f" {extra}" if extra else ""
        lines_rust.append(f"{path} {WORK}/{name}/rust/{index}{suffix}")
        lines_c.append(f"{path} {WORK}/{name}/c/{index}{suffix}")
    shutil.rmtree(f"{WORK}/{name}", ignore_errors=True)
    rust = run(RUST, [command], lines_rust)
    c = run(C, [command], lines_c)
    rust = [line.replace(f"{WORK}/{name}/rust", "DEST") + " | " + tree(f"{WORK}/{name}/rust/{i}")
            for i, line in enumerate(rust)]
    c = [line.replace(f"{WORK}/{name}/c", "DEST") + " | " + tree(f"{WORK}/{name}/c/{i}") for i, line in enumerate(c)]
    total = len(files)
    passed = sum(1 for i in range(total) if i < len(rust) and i < len(c) and rust[i] == c[i])
    first = next((f"case {i}: {files[i]}\n    rust: {rust[i][:400]}\n    c:    {c[i][:400]}"
                  for i in range(total) if rust[i] != c[i]), None)
    results.append((name, passed, total, first))
    print(f"{name}: {passed}/{total}" + (f"\n  first divergence {first}" if first else ""), flush=True)


def write_bundle(root, files, manifest_changes=None, extra=None, launcher="bin/app"):
    import hashlib
    shutil.rmtree(root, ignore_errors=True)
    os.makedirs(root)
    declared = []
    for relative, data in files.items():
        path = os.path.join(root, relative)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "wb") as handle:
            handle.write(data)
        declared.append({"path": relative, "bytes": len(data), "sha256": hashlib.sha256(data).hexdigest()})
    manifest = {"schemaVersion": 2,
                "application": {"identifier": "dev.pam.example", "name": "Example", "version": "1.0.0"},
                "project": "app", "entry": "app/index.php", "launcher": launcher,
                "runtime": {"pamDesktop": "2.3.1", "php": "8.5.0", "phpBinary": "php"},
                "target": {"operatingSystem": "linux", "architecture": "x86_64", "abi": "gnu"},
                "sourceDateEpoch": 1, "files": sorted(declared, key=lambda f: f["path"])}
    for key, value in (manifest_changes or {}).items():
        if value is ...:
            manifest.pop(key)
        else:
            manifest[key] = value
    for relative, data in (extra or {}).items():
        path = os.path.join(root, relative)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "wb") as handle:
            handle.write(data)
    with open(os.path.join(root, "manifest.json"), "w") as handle:
        handle.write(manifest if isinstance(manifest, str) else json.dumps(manifest))
    return root


BUNDLE_FILES = {"app/index.php": b"<?php echo 1;", "bin/app": b"#!/bin/sh\n", "runtime/php": b"\x7fELF"}


def bundle_cases(directory):
    roots = []
    cases = [({}, None), ({"schemaVersion": 3}, None), ({"application": {"identifier": "x"}}, None),
             ({"files": ...}, None), ({"project": "../app"}, None), ({"entry": "/abs"}, None),
             ({"launcher": "./bin/app"}, None), ({"launcher": "bin/./app"}, None), ({}, {"undeclared.txt": b"x"}),
             ({"application": {"identifier": "dev.pam.example", "name": "E", "version": "v1"}}, None),
             ({"files": [{"path": "app/index.php", "bytes": 1, "sha256": "00" * 32}]}, None),
             ({"extra": True, "application": {"identifier": "dev.pam.example", "name": "E", "version": "1.0.0",
                                              "unknown": 1}}, None),
             ({"schemaVersion": "2"}, None), ({"files": {}}, None), ({"files": [[]]}, None)]
    for index, (changes, extra) in enumerate(cases):
        roots.append(write_bundle(os.path.join(directory, f"b{index}"), BUNDLE_FILES, changes, extra))
    tampered = write_bundle(os.path.join(directory, "tampered"), BUNDLE_FILES)
    with open(os.path.join(tampered, "runtime/php"), "wb") as handle:
        handle.write(b"\x7fELG")
    roots.append(tampered)
    sized = write_bundle(os.path.join(directory, "sized"), BUNDLE_FILES)
    with open(os.path.join(sized, "runtime/php"), "ab") as handle:
        handle.write(b"!")
    roots.append(sized)
    linked = write_bundle(os.path.join(directory, "linked"), BUNDLE_FILES)
    os.symlink("app", os.path.join(linked, "applink"))
    roots.append(linked)
    missing = write_bundle(os.path.join(directory, "missing"), BUNDLE_FILES)
    os.remove(os.path.join(missing, "bin/app"))
    roots.append(missing)
    bad = os.path.join(directory, "badjson")
    os.makedirs(bad, exist_ok=True)
    for index, text in enumerate(["{", "[]", "", '{"schemaVersion":2}', "null"]):
        path = os.path.join(bad, str(index))
        os.makedirs(path, exist_ok=True)
        with open(os.path.join(path, "manifest.json"), "w") as handle:
            handle.write(text)
        roots.append(path)
    # Values serde skips (unknown fields, the inside of a value of the wrong
    # type) are read with ignore_value: any depth, no UTF-8/number checks.
    template = write_bundle(os.path.join(directory, "template"), BUNDLE_FILES)
    with open(os.path.join(template, "manifest.json"), "rb") as handle:
        base = json.dumps(json.load(handle), separators=(",", ":")).encode()
    raws = [b"[" * 300 + b"]" * 300, b'{"a":' * 200 + b"1" + b"}" * 200, b'"\xff\xfe"', b'"\\ud800"', b"1e400",
            b"-1e-400", b"[1,]", b'{"a":1,}', b"[1 2]", b'{"a" 1}', b"{1:2}", b"-", b"01", b"1.", b"1e", b"1e+",
            b'"\\x"', b'"\\u12"', b"[" * 300, b'["\x01"]', b"tru", b"[,1]", b'{"a":}', b"[]", b"{}", b"nul",
            b'[{"k":[1,{"x":"\xc3"}]}]', b"18446744073709551616", b"[" * 5000 + b"]" * 5000]
    for index, raw in enumerate(raws):
        for where, text in [("top", base[:-1] + b',"zz":' + raw + b"}"),
                            ("typed", base.replace(b'"schemaVersion":2', b'"schemaVersion":' + raw, 1)),
                            ("nested", base.replace(b'"application":{', b'"application":{"zz":' + raw + b",", 1))]:
            path = os.path.join(directory, f"raw{index}-{where}")
            shutil.rmtree(path, ignore_errors=True)
            shutil.copytree(template, path, symlinks=True)
            with open(os.path.join(path, "manifest.json"), "wb") as handle:
                handle.write(text)
            roots.append(path)
    roots.append(os.path.join(directory, "does-not-exist"))
    return roots


def apply_option_cases():
    sha = "ab" * 32
    rows = [["--parent", "12", "--bundle", "/a", "--archive", "/b", "--sha256", sha],
            ["--parent", "12", "--bundle", "/a", "--archive", "/b", "--sha256", sha, "--launcher", "bin/x"],
            ["--parent", "0", "--bundle", "/a", "--archive", "/b", "--sha256", sha],
            ["--parent", "+7", "--bundle", "/a", "--archive", "/b", "--sha256", sha],
            ["--parent", "4294967296", "--bundle", "/a", "--archive", "/b", "--sha256", sha],
            ["--parent", "12", "--bundle", "/a", "--archive", "/b", "--sha256", sha.upper()],
            ["--parent", "12", "--bundle", "/a", "--archive", "/b"], ["--parent"], ["parent", "1"], [],
            ["--parent", "1", "--parent", "2"], ["--parent", "1", "--bundle", "/a", "--archive", "/b",
                                                 "--sha256", sha, "--other", "x"],
            ["--bundle", "/a"], ["--parent", "x", "--bundle", "/a"], ["--parent", "1"],
            ["--parent", "1", "--bundle", "/a"], ["--parent", "1", "--bundle", "/a", "--archive", "/b",
                                                   "--sha256", "short"]]
    return [" ".join(hexs(argument) for argument in row) for row in rows]


def authorize_cases():
    fixture = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                           "fixtures/pam-v2.2.9-linux-x86_64.update.json")
    with open(fixture, "rb") as handle:
        genuine = handle.read()
    issued = 1793159360
    document = json.loads(genuine)
    lines = [f"- v2.2.9 - {genuine.hex()}", f"- v2.2.9 {issued + 60} {genuine.hex()}",
             f"- v2.2.9 {issued + 31 * 86400 + 1} {genuine.hex()}", f"- v2.2.9 {issued - 3600} {genuine.hex()}",
             f"- v2.2.8 - {genuine.hex()}", f"{'00' * 32} v2.2.9 - {genuine.hex()}",
             f"- v2.2.9 - {json.dumps(document, indent=3).encode().hex()}",
             f"- v2.2.9 - {json.dumps(dict(reversed(list(document.items())))).encode().hex()}",
             f"- v2.2.9 - {b''.hex()}", f"- v2.2.9 - {b'[1]'.hex()}", f"- v2.2.9 - {b'{x'.hex()}",
             f"- v2.2.9 - {(b' ' * 300000).hex()}"]
    for key in ["manifestSignature", "signingPublicKey", "signingIdentitySha256", "artifact", "releaseVersion",
                "platformCode", "issuedAtUnix", "expiresAtUnix", "surfaceCode"]:
        changed = dict(document)
        changed.pop(key)
        lines.append(f"- v2.2.9 {issued} {json.dumps(changed).encode().hex()}")
    for key, value in [("manifestSignature", 5), ("manifestSignature", "AAAA"), ("signingPublicKey", "QyBd"),
                       ("platformCode", 2), ("revision", "x"), ("artifact", {"path": "x"})]:
        lines.append(f"- v2.2.9 - {json.dumps(dict(document, **{key: value})).encode().hex()}")
    for mutated in mutate(genuine, 80):
        lines.append(f"- v2.2.9 - {mutated.hex()}")
    # Manifests signed here (pinned by identity) whose strings hold NUL.
    seed = "07" * 32
    public_hex, _ = sign(seed, b"")
    public = bytes.fromhex(public_hex)
    identity = hashlib.sha256(public).hexdigest()

    def signed(changes, artifact_changes=None, signature_suffix=""):
        body = dict(document)
        body.pop("manifestSignature")
        body["signingPublicKey"] = base64.b64encode(public).decode()
        body["signingIdentitySha256"] = identity
        body.update(changes)
        if artifact_changes:
            body["artifact"] = dict(body["artifact"], **artifact_changes)
        canonical = json.dumps(body, sort_keys=True, separators=(",", ":"), ensure_ascii=False).encode()
        _, signature = sign(seed, canonical)
        body["manifestSignature"] = base64.b64encode(bytes.fromhex(signature)).decode() + signature_suffix
        return f"{identity} v2.2.9 - {json.dumps(body, ensure_ascii=False).encode().hex()}"

    lines += [signed({}), signed({"releaseVersion": "v2.2.9\x00"}), signed({"releaseVersion": "v2.2\x00.9"}),
              signed({}, {"path": "files/candidate.tar.gz\x00x"}), signed({}, {"sha256": "0" * 63 + "\x00"}),
              signed({"signingIdentitySha256": identity + "\x00"}),
              signed({"signingPublicKey": base64.b64encode(public).decode() + "\x00"}),
              signed({}, signature_suffix="\x00"), signed({"note": "a\x00b"})]
    return lines


def pam_archives(directory):
    os.makedirs(directory, exist_ok=True)
    F, D, S = tarfile.REGTYPE, tarfile.DIRTYPE, tarfile.SYMTYPE
    root = "pam-v2.2.9-linux-x86_64"
    sets = [[dict(name=root, type=D), dict(name=f"{root}/bin", type=D), dict(name=f"{root}/bin/pam-run", data=b"#!", mode=0o755)],
            [dict(name="other/x", data=b"x")], [dict(name=f"{root}/../x", data=b"x")], [dict(name=f"./{root}/x", data=b"x")],
            [dict(name=f"{root}/l", type=S, link="x")], [dict(name=f"{root}/x", data=b"x"), dict(name="x", data=b"y")],
            [dict(name="other", type=D)], [], [dict(name=f"{root}/./y", data=b"y")]]
    files = []
    for index, members in enumerate(sets):
        path = os.path.join(directory, f"p{index}.tar.gz")
        with open(path, "wb") as handle:
            handle.write(gzip.compress(tar_bytes(members), mtime=0))
        files.append(path)
    return files, root


def dev_link_cases():
    texts = ["", "[Default Applications]\nx-scheme-handler/demo=pam.desktop;\n",
             "[Added Associations]\ntext/plain=editor.desktop;\n\n[Default Applications]\nx-scheme-handler/demo=browser.desktop;other.desktop;\n",
             "[Default Applications]\r\n x-scheme-handler/demo = a.desktop \r\n[Other]\nx=y", "no sections\n",
             "[Default Applications]\nx-scheme-handler/demo=a\n[Default Applications]\nx-scheme-handler/demo=b\n",
             "\u3000[Default Applications]\u00a0\nx-scheme-handler/demo\u2003=\u2028a.desktop;\u0085\n",
             "[Default Applications]\n\u200bx-scheme-handler/demo=a\n\u1680x-scheme-handler/demo\u205f= b \u202f\n"]
    lines = []
    for text in texts:
        for handler in [None, "pam.desktop", "a;b;", " spaced ", "", "\u3000wide\u00a0", "\u200bzw\u200b"]:
            for mime in ["x-scheme-handler/demo", "x-scheme-handler/other"]:
                lines.append(f"{hexs(text)} {mime} {hexs(handler) if handler is not None else '-'}")
    return lines


def affirmative_cases():
    words = ["y", "Y", "yes", "YES", "s", "sim", "Sim", "no", "", "y\n", " yes \r\n", "\u3000y\u00a0", "\u2028sim\u0085",
             "\u200by", "y\x00", "\x00y", "yé", "ÿ", "yes\u205f\n", "\tS\x0b", "si m", "yess"]
    return [w.encode().hex() for w in words]


def identity_cases(directory):
    outputs = [(b"pam 2.2.9\n", 0), (b"pam 2.2.9", 0), (b"  pam 2.2.9 \r\n", 0), (b"\xe3\x80\x80pam 2.2.9\xc2\xa0\n", 0),
               (b"pam 2.2.9\r", 0), (b"pam 2.2.9\x00\n", 0), (b"pam 2.2.9\n", 3), (b"", 0), (b"\n", 0),
               (b"pam 2.2.9\xff\n", 0), (b"pam 2.2.8\nmore", 0), (b"pam\t2.2.9", 0), (b"x" * 5000 + b"\n", 0),
               (b"\x85pam 2.2.9", 0), (b"pam 2.2.9\u2028".decode("unicode_escape").encode(), 0)]
    lines = []
    for index, (output, code) in enumerate(outputs):
        root = os.path.join(directory, f"r{index}")
        os.makedirs(os.path.join(root, "bin"), exist_ok=True)
        with open(os.path.join(root, "bin", "out"), "wb") as handle:
            handle.write(output)
        script = os.path.join(root, "bin", "pam-run")
        with open(script, "w") as handle:
            handle.write(f"#!/bin/sh\ncat '{root}/bin/out'\nexit {code}\n")
        os.chmod(script, 0o755)
        for release in ["v2.2.9", "2.2.9", "vv2.2.9"]:
            lines.append(f"{root} {release}")
    missing = os.path.join(directory, "missing")
    os.makedirs(missing, exist_ok=True)
    lines.append(f"{missing} v2.2.9")
    return lines


class LoopbackServer:
    """A thread answering every connection on 127.0.0.1 with `behaviour`."""

    def __init__(self, behaviour):
        self.listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen(8)
        self.port = self.listener.getsockname()[1]
        self.behaviour = behaviour
        self.running = True
        self.thread = threading.Thread(target=self.loop, daemon=True)
        self.thread.start()

    def loop(self):
        self.listener.settimeout(0.2)
        while self.running:
            try:
                client, _ = self.listener.accept()
            except OSError:
                continue
            threading.Thread(target=self.serve, args=(client,), daemon=True).start()

    def serve(self, client):
        try:
            client.settimeout(5)
            self.behaviour(client)
        except OSError:
            pass
        finally:
            client.close()

    def stop(self):
        self.running = False
        self.thread.join()
        self.listener.close()


def read_head(client):
    data = b""
    while b"\r\n\r\n" not in data:
        chunk = client.recv(4096)
        if not chunk:
            break
        data += chunk
    return data


def ws_frame(opcode, payload):
    head = bytes([0x80 | opcode])
    if len(payload) < 126:
        head += bytes([len(payload)])
    else:
        head += bytes([126]) + struct.pack(">H", len(payload))
    return head + payload


def ws_read(client):
    head = client.recv(2)
    if len(head) < 2:
        return None, b""
    length = head[1] & 0x7F
    if length == 126:
        length = struct.unpack(">H", client.recv(2))[0]
    mask = client.recv(4) if head[1] & 0x80 else b"\0\0\0\0"
    data = b""
    while len(data) < length:
        data += client.recv(length - len(data))
    return head[0] & 0x0F, bytes(b ^ mask[i % 4] for i, b in enumerate(data))


def ws_accept(client, extra=b""):
    head = read_head(client).decode("latin-1")
    key = [line.split(":", 1)[1].strip() for line in head.split("\r\n") if line.lower().startswith("sec-websocket-key:")][0]
    digest = base64.b64encode(hashlib.sha1((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()).digest())
    client.sendall(b"HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                   b"Sec-WebSocket-Accept: " + digest + b"\r\n\r\n" + extra)


def ws_echo(client):
    ws_accept(client, ws_frame(1, b"hello"))
    while True:
        opcode, data = ws_read(client)
        if opcode is None or opcode == 8:
            return
        if opcode == 1:
            client.sendall(ws_frame(1, b"echo:" + data))


def ws_close_at_once(client):
    ws_accept(client, ws_frame(8, struct.pack(">H", 1000) + b"bye"))
    ws_read(client)


def ws_binary(client):
    ws_accept(client, ws_frame(2, b"\x00\x01"))
    ws_read(client)


def ws_bad_accept(client):
    read_head(client)
    client.sendall(b"HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                   b"Sec-WebSocket-Accept: AAAAAAAAAAAAAAAAAAAAAAAAAAA=\r\n\r\n")


def http_ok(client):
    read_head(client)
    client.sendall(b"HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok")


def hang_up(client):
    client.recv(1)


def websocket_section():
    if ONLY and "ws" not in ONLY:
        return
    servers = {name: LoopbackServer(behaviour) for name, behaviour in
               [("echo", ws_echo), ("close", ws_close_at_once), ("binary", ws_binary), ("accept", ws_bad_accept),
                ("http", http_ok), ("hangup", hang_up)]}
    probe = socket.socket()
    probe.bind(("127.0.0.1", 0))
    closed = probe.getsockname()[1]
    probe.close()
    port = lambda name: servers[name].port
    lines = [f"ws://127.0.0.1:{port('echo')}/socket {'hi ☃'.encode().hex()}", f"ws://127.0.0.1:{port('echo')}/",
             f"ws://localhost:{port('echo')}/two-addresses {b'x'.hex()}",
             f"ws://127.0.0.1:{closed}/", f"ws://localhost:{closed}/", f"wss://127.0.0.1:{closed}/",
             f"wss://127.0.0.1:{port('hangup')}/", f"wss://localhost:{port('http')}/",
             f"ws://127.0.0.1:{port('http')}/", f"ws://127.0.0.1:{port('hangup')}/",
             f"ws://127.0.0.1:{port('accept')}/", f"ws://127.0.0.1:{port('close')}/",
             f"ws://127.0.0.1:{port('binary')}/", f"ws://[::1]:{closed}/", "ws://127.0.0.1:0/",
             "wss://user:pw@127.0.0.1/", "http://127.0.0.1/", "ws://bad\thost/", "ws://b_d.invalid..x:99999/"]
    try:
        compare("ws", ["ws"], lines)
    finally:
        for server in servers.values():
            server.stop()


def http_scenario(client):
    """One raw HTTP exchange chosen by the request path (keep-alive off)."""
    import time
    head = read_head(client)
    if b"\r\n\r\n" not in head:
        return
    request_line = head.split(b"\r\n", 1)[0].decode("latin-1")
    path = request_line.split(" ")[1] if " " in request_line else "/"
    length = 0
    for line in head.split(b"\r\n"):
        if line.lower().startswith(b"content-length:"):
            length = int(line.split(b":", 1)[1])
    body = head.split(b"\r\n\r\n", 1)[1]
    while len(body) < length:
        chunk = client.recv(65536)
        if not chunk:
            break
        body += chunk

    def answer(status, headers=b"", payload=b"", declared=None):
        declared = len(payload) if declared is None else declared
        client.sendall(f"HTTP/1.1 {status}\r\nConnection: close\r\nContent-Length: {declared}\r\n".encode()
                       + headers + b"\r\n" + payload)

    parts = path.strip("/").split("/")
    if parts[0] == "code" and (len(parts) != 3 or re.fullmatch(r"\d{3}", parts[1]) is None
                               or re.fullmatch(r"([0-9a-f]{2})*", parts[2]) is None):
        parts = ["missing"]
    if parts[0] == "status":
        code = int(parts[1])
        answer(f"{code} X", payload=b"" if code in (204, 304) else b"ok")
    elif parts[0] == "redirect":
        left = int(parts[1])
        if left == 0:
            answer("200 OK", payload=b"arrived")
        else:
            target = f"/redirect/{left - 1}/{parts[2]}"
            if parts[2] == "abs":
                target = f"http://127.0.0.1:{client.getsockname()[1]}{target}"
            elif parts[2] == "rel":
                target = f"../{left - 1}/rel"
            answer("302 Found", f"Location: {target}\r\n".encode(), b"moved")
    elif path == "/nolocation":
        answer("302 Found", payload=b"x")
    elif path == "/ftp":
        answer("302 Found", b"Location: ftp://127.0.0.1/x\r\n", b"x")
    elif path == "/https":
        answer("301 Moved", f"Location: https://127.0.0.1:{client.getsockname()[1]}/status/200\r\n".encode())
    elif path == "/truncated":
        answer("200 OK", payload=b"12345", declared=10)
    elif path == "/chunked":
        client.sendall(b"HTTP/1.1 200 OK\r\nConnection: close\r\nTransfer-Encoding: chunked\r\n\r\n"
                       b"5\r\nhello\r\n6\r\n world\r\n0\r\n\r\n")
    elif path == "/badchunk":
        client.sendall(b"HTTP/1.1 200 OK\r\nConnection: close\r\nTransfer-Encoding: chunked\r\n\r\nzz\r\nhello\r\n")
    elif path == "/hang":
        time.sleep(2)
    elif path == "/hangbody":
        answer("200 OK", payload=b"ab", declared=10)
        time.sleep(2)
    elif path == "/close":
        return
    elif path == "/garbage":
        client.sendall(b"HELLO WORLD\r\n\r\n")
    elif path == "/big":
        answer("200 OK", payload=b"z" * 1000)
    elif path == "/eof":
        client.sendall(b"HTTP/1.0 200 OK\r\n\r\nuntil close")
    elif path == "/noreason":
        client.sendall(b"HTTP/1.1 200\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok")
    elif path == "/weird":
        client.sendall(b"HTTP/1.1 999 Odd\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok")
    elif path == "/headers":
        answer("200 OK", b"Set-Cookie: a=1\r\nSet-Cookie: b=2\r\nX-Empty:\r\nX-Spaced:   v  \r\nX-Utf8: \xc3\xa9\r\n", b"h")
    elif path == "/huge":
        answer("200 OK", b"X-Huge: " + b"h" * 200000 + b"\r\n", b"h")
    elif path == "/echo":
        answer("200 OK", payload=request_line.encode() + b"|" + body)
    elif path == "/headers-echo":
        # Each line without trailing blanks: an empty value is sent "name: " by
        # ureq and "name:" by libcurl, the same header (RFC 9110 5.5, OWS).
        lines = sorted(line.decode("latin-1").lower().rstrip() for line in head.split(b"\r\n\r\n")[0].split(b"\r\n")[1:]
                       if not line.lower().startswith(b"user-agent:"))
        answer("200 OK", payload="|".join(lines).encode())
    elif parts[0] == "code":
        # /code/<status>/<hex location>
        answer(f"{parts[1]} Moved", b"Location: " + bytes.fromhex(parts[2]) + b"\r\n", b"moved")
    else:
        answer("404 Not Found", payload=b"missing")


def network_section():
    if ONLY and "http" not in ONLY and "download" not in ONLY:
        return
    server = LoopbackServer(http_scenario)
    base = f"http://127.0.0.1:{server.port}"
    probe = socket.socket()
    probe.bind(("127.0.0.1", 0))
    closed = probe.getsockname()[1]
    probe.close()
    paths = ["/status/200", "/status/204", "/status/304", "/status/404", "/status/500", "/status/101",
             "/redirect/1/abs", "/redirect/3/abs", "/redirect/4/abs", "/redirect/2/rel", "/redirect/3/root",
             "/redirect/11/root", "/nolocation", "/ftp", "/https", "/truncated", "/chunked", "/badchunk", "/hang",
             "/hangbody", "/close", "/garbage", "/big", "/eof", "/noreason", "/weird", "/headers", "/huge"]
    downloads = [f"0 2000 500 100 {hexs(base + path)}" for path in paths]
    downloads += [f"1 2000 500 100 {hexs(base + '/status/200')}", f"0 2000 500 100 {hexs(f'http://127.0.0.1:{closed}/')}",
                  f"1 2000 500 100 {hexs(f'https://127.0.0.1:{closed}/')}", f"0 2000 500 100 {hexs('not a url')}",
                  f"0 2000 500 100 {hexs('http://exa mple.com/')}", f"0 2000 500 2 {hexs(base + '/chunked')}",
                  f"0 2000 500 11 {hexs(base + '/chunked')}", f"1 2000 500 100 {hexs('ftp://127.0.0.1/x')}",
                  f"0 2000 500 100 {hexs('http://[::1]:' + str(closed) + '/')}",
                  f"0 2000 500 100 {hexs(base + '/status/200#fragment')}", f"1 2000 500 100 {hexs('HTTP://127.0.0.1/')}"]
    tls_server = None
    certificate = os.path.join(WORK, "tls-cert.pem")
    key = os.path.join(WORK, "tls-key.pem")
    # A self-signed leaf (not a CA): no root vouches for it.
    subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", key, "-out", certificate,
                    "-days", "2", "-subj", "/CN=localhost", "-addext", "basicConstraints=critical,CA:FALSE",
                    "-addext", "subjectAltName=DNS:localhost,IP:127.0.0.1"], check=True, capture_output=True)
    import ssl
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(certificate, key)

    def tls_scenario(client):
        try:
            wrapped = context.wrap_socket(client, server_side=True)
        except (ssl.SSLError, OSError):
            return
        http_scenario(wrapped)

    tls_server = LoopbackServer(tls_scenario)
    hang = LoopbackServer(hang_up)
    tls = f"127.0.0.1:{tls_server.port}"
    local = f"http://localhost:{server.port}"
    code = lambda status, location: f"{base}/code/{status}/{location.encode('latin-1').hex()}"
    redirects = [code(307, "/echo"), code(308, "/echo"), code(303, "/echo"), code(301, "/echo"), code(302, "../../x"),
                 code(302, "http://exa mple/"), code(302, "/caf\u00e9"), code(302, "//127.0.0.1:" + str(server.port) + "/echo"),
                 code(302, "?q=1"), code(302, "./echo"), code(302, "headers-echo"), code(300, "/echo"),
                 code(399, "/echo"), code(305, "/echo"), code(302, ""), code(302, "/echo#frag"),
                 code(302, local + "/headers-echo"), code(302, f"https://{tls}/status/200")]
    exchanges = []
    for target in redirects:
        for method, body in [("GET", "-"), ("POST", hexs("payload")), ("DELETE", "-"), ("HEAD", "-")]:
            exchanges.append(f"{method} {hexs(target)} 2000 500 - 1 {hexs('Authorization:secret' + chr(10) + 'Cookie:c=1')} {body}")
    exchanges += [f"GET {hexs(base + '/headers-echo')} 2000 500 - 0 {hexs('X-One:1' + chr(10) + 'Accept:text/x' + chr(10) + 'Expect:')} -",
                  f"POST {hexs(base + '/headers-echo')} 2000 500 - 0 - {hexs('abc')}",
                  f"GET {hexs(f'https://{tls}/status/200')} 2000 500 - 0 - -",
                  f"GET {hexs(f'https://localhost:{tls_server.port}/status/200')} 2000 500 - 0 - -",
                  f"GET {hexs(f'https://127.0.0.1:{hang.port}/')} 2000 500 - 0 - -",
                  f"GET {hexs(f'https://127.0.0.1:{server.port}/status/200')} 2000 500 - 0 - -",
                  f"GET {hexs('http://nothing.invalid/')} 2000 500 - 0 - -",
                  f"GET {hexs('http://127.0.0.1:99999/')} 2000 500 - 0 - -",
                  f"GET {hexs('/relative')} 2000 500 - 0 - -", f"GET {hexs('127.0.0.1:80')} 2000 500 - 0 - -",
                  f"GET {hexs('HTTP://127.0.0.1:' + str(closed) + '/')} 2000 500 - 0 - -",
                  f"GET {hexs(base + '/hang')} 2000 5000 300 0 - -"]
    downloads += [f"1 2000 500 100 {hexs(f'https://{tls}/status/200')}",
                  f"1 2000 500 100 {hexs(f'https://localhost:{tls_server.port}/status/200')}",
                  f"1 2000 500 100 {hexs(f'https://127.0.0.1:{hang.port}/')}",
                  f"1 2000 500 100 {hexs(f'https://127.0.0.1:{server.port}/status/200')}",
                  f"0 2000 500 100 {hexs('http://nothing.invalid/')}", f"0 2000 500 100 {hexs('/relative')}",
                  f"0 2000 500 100 {hexs('http://[::1')}", f"0 2000 500 100 {hexs('http://h@/')}",
                  f"0 2000 500 100 {hexs('')}", f"0 2000 500 100 {hexs('http:///x')}",
                  f"0 2000 500 100 {hexs('a' * 70 + '://x/')}"]
    downloads += [f"0 2000 500 100 {hexs(target)}" for target in redirects]
    for path in paths:
        for follow in ["0", "1"]:
            exchanges.append(f"GET {hexs(base + path)} 2000 500 - {follow} - -")
    exchanges += [f"POST {hexs(base + '/echo')} 2000 500 - 0 {hexs('Content-Type:text/plain')} {hexs('body')}",
                  f"PUT {hexs(base + '/echo')} 2000 500 - 0 - {hexs('')}", f"DELETE {hexs(base + '/echo')} 2000 500 - 0 - {hexs('x')}",
                  f"GET {hexs(base + '/echo')} 2000 500 - 0 {hexs('Content-Length:5')} -",
                  f"GET {hexs(base + '/echo')} 2000 500 - 0 {hexs('X-Bad:a' + chr(13) + chr(10) + 'Injected: 1')} -",
                  f"GET {hexs(base + '/echo')} 2000 500 - 0 {hexs('Bad Name:v')} -",
                  f"GET {hexs(base + '/echo')} 2000 500 - 0 {hexs('X-Empty:')} -",
                  f"B@D {hexs(base + '/echo')} 2000 500 - 0 - -", f"get {hexs(base + '/echo')} 2000 500 - 0 - -",
                  f"PATCH {hexs(base + '/echo')} 2000 500 - 0 - {hexs('p')}",
                  f"GET {hexs(f'http://127.0.0.1:{closed}/')} 2000 500 - 0 - -",
                  f"GET {hexs('not a url')} 2000 500 - 0 - -", f"GET {hexs('http://exa mple.com/')} 2000 500 - 0 - -",
                  f"GET {hexs('ftp://127.0.0.1/x')} 2000 500 - 0 - -", f"GET {hexs('http://[::1]:' + str(closed) + '/')} 2000 500 - 0 - -",
                  f"GET {hexs(base + '/hang')} 2000 5000 300 0 - -", f"GET {hexs(base + '/hangbody')} 2000 5000 300 0 - -",
                  f"GET {hexs(base + '/status/200#frag')} 2000 500 - 0 - -", f"GET {hexs(base)} 2000 500 - 0 - -"]
    def steady(rust, c):
        # How much of an oversized head ureq had read when it gave up
        # depends on how the reads fell: only the limit is compared.
        pattern = re.compile(r"response header is too big: \d+ > ")
        return ([pattern.sub("response header is too big: N > ", line) for line in rust],
                [pattern.sub("response header is too big: N > ", line) for line in c])

    try:
        compare("download", ["download"], downloads, post=steady)
        compare("http", ["http"], exchanges, post=steady)
    finally:
        server.stop()
        tls_server.stop()
        hang.stop()


def secure_interop():
    """Secrets written by one side and read by the other (file store)."""
    if ONLY and "secure-interop" not in ONLY:
        return

    def c(method, **fields):
        return call(method, sorted([(k, 1, v) for k, v in fields.items()], key=lambda e: e[0]))

    values = {"short": "abc", "empty": "", "inline-max": "i" * 1024, "file": "f" * 1025, "big": "é" * 20000,
              "unicode ☃": "valor ☃", "nul\x00key": "a\x00b", "nul-file": "\x00" * 2000}
    writes = [c("set", key=k, value=v) for k, v in values.items()] + [c("delete", key="short")]
    reads = [c("get", key=k) for k in values] + [c("get", key="missing")]
    total, passed, first = 0, 0, None
    for writer, reader, label in [(RUST, C, "rust-wrote/c-read"), (C, RUST, "c-wrote/rust-read")]:
        directory = f"{WORK}/interop-{label.replace('/', '-')}"
        shutil.rmtree(directory, ignore_errors=True)
        run(writer, ["trace", "secure-file", directory], writes)
        own = run(writer, ["trace", "secure-file", directory], reads)
        other = run(reader, ["trace", "secure-file", directory], reads)
        for index, (a, b) in enumerate(zip(own, other)):
            total += 1
            if a == b and a.startswith("1 "):
                passed += 1
            elif first is None:
                first = f"{label} case {index}: own {a[:120]} other {b[:120]}"
    results.append(("secure-interop", passed, total, first))
    print(f"secure-interop: {passed}/{total}" + (f"\n  first divergence {first}" if first else ""), flush=True)


def update_bundle(root, version, identifier="dev.pam.example", tamper=False):
    files = dict(BUNDLE_FILES)
    files["app/version.txt"] = version.encode()
    write_bundle(root, files, {"application": {"identifier": identifier, "name": "Example", "version": version}})
    if tamper:
        with open(os.path.join(root, "app/version.txt"), "ab") as handle:
            handle.write(b"!")


def tar_directory(source, archive, roots):
    buffer = io.BytesIO()
    def pinned(info):
        # Both sides must get the same archive (its SHA-256 lands in the
        # rejection marker) even when their trees are written a second apart.
        info.mtime = int(NOW)
        return info

    with tarfile.open(fileobj=buffer, mode="w", format=tarfile.USTAR_FORMAT) as tar:
        for name in roots:
            tar.add(os.path.join(source, name), arcname=name, filter=pinned)
    with open(archive, "wb") as handle:
        handle.write(gzip.compress(buffer.getvalue(), mtime=0))


def apply_scenarios():
    """Staged bundles applied by each side's apply-update; outcome and trees compared."""
    if ONLY and "apply" not in ONLY:
        return
    import hashlib
    import time
    global NOW
    NOW = time.time() - 1
    dead = subprocess.Popen(["true"])
    dead.wait()
    parent = str(dead.pid)
    names = ["success", "launcher", "hash-mismatch", "other-app", "two-roots", "tampered", "not-gzip",
             "recover-backup", "resume-installed", "missing-both", "symlink-bundle", "relative-bundle"]
    total, passed, first = 0, 0, None
    for name in names:
        outcomes = {}
        for side, binary in (("rust", RUST), ("c", C)):
            base = f"{WORK}/apply/{side}/{name}"
            shutil.rmtree(base, ignore_errors=True)
            install = f"{base}/install"
            stage = f"{base}/install/.pam-update-dev.pam.example-2.0.0-0000000000000000"
            os.makedirs(stage)
            bundle = f"{install}/Example"
            update_bundle(bundle, "1.0.0")
            source = f"{base}/source"
            update_bundle(f"{source}/Example", "2.0.0", identifier="dev.pam.other" if name == "other-app" else "dev.pam.example",
                          tamper=name == "tampered")
            roots = ["Example"]
            if name == "two-roots":
                update_bundle(f"{source}/Second", "2.0.0")
                roots.append("Second")
            archive = f"{stage}/update.tar.gz"
            tar_directory(source, archive, roots)
            if name == "not-gzip":
                with open(archive, "wb") as handle:
                    handle.write(b"plain")
            digest = hashlib.sha256(open(archive, "rb").read()).hexdigest()
            if name == "hash-mismatch":
                digest = "00" * 32
            arguments = ["--parent", parent, "--bundle", bundle, "--archive", archive, "--sha256", digest]
            if name == "launcher":
                with open(f"{bundle}/bin/app", "w") as handle:
                    handle.write("#!/bin/sh\nexit 0\n")
                arguments += ["--launcher", "bin/does-not-exist"]
            if name == "recover-backup":
                os.rename(bundle, f"{install}/.Example.previous")
                with open(f"{install}/.Example.update-transaction.json", "w") as handle:
                    handle.write(json.dumps({"schemaVersion": 1, "archiveSha256": digest}))
            if name == "resume-installed":
                os.rename(bundle, f"{install}/.Example.previous")
                update_bundle(bundle, "2.0.0")
                with open(f"{install}/.Example.update-transaction.json", "w") as handle:
                    handle.write(json.dumps({"schemaVersion": 1, "archiveSha256": digest}))
            if name == "missing-both":
                shutil.rmtree(bundle)
                with open(f"{install}/.Example.update-transaction.json", "w") as handle:
                    handle.write(json.dumps({"schemaVersion": 1, "archiveSha256": digest}))
            if name == "symlink-bundle":
                os.rename(bundle, f"{install}/Real")
                os.symlink("Real", bundle)
            if name == "relative-bundle":
                arguments[3] = "install/Example"
            shutil.rmtree(source)
            line = " ".join(hexs(a) for a in arguments)
            answer = run(binary, ["apply"], [line], cwd=base)[0]
            outcomes[side] = answer.replace(base, "BASE") + " | " + tree(install).replace(
                f"{os.path.basename(base)}", "X")
        total += 1
        if outcomes["rust"] == outcomes["c"]:
            passed += 1
        elif first is None:
            first = f"{name}\n    rust: {outcomes['rust'][:600]}\n    c:    {outcomes['c'][:600]}"
        print(f"  apply {name}: {'same' if outcomes['rust'] == outcomes['c'] else 'DIFF'}: {outcomes['c'][:140]}")
    NOW = None
    results.append(("apply", passed, total, first))
    print(f"apply: {passed}/{total}" + (f"\n  first divergence {first}" if first else ""), flush=True)


def manifest_cases(directory):
    key = "ab" * 32
    documents = [
        {}, {"id": "dev.pam.app", "name": "App", "version": "1.0.0", "build": 7},
        {"id": "Bad Id"}, {"id": 5}, {"entry": "public/index.php"}, {"entry": "../x.php"}, {"entry": ""},
        {"urlSchemes": ["myapp", "other-scheme"]}, {"urlSchemes": ["http"]}, {"urlSchemes": ["My"]},
        {"urlSchemes": "x"}, {"urlSchemes": ["a"] * 9}, {"urlSchemes": []}, {"urlSchemes": [5]},
        {"singleInstance": False}, {"singleInstance": True}, {"singleInstance": "yes"},
        {"window": {"title": "T", "width": 800, "height": 600.5, "minWidth": 0, "minHeight": 300,
                    "resizable": False, "remember": False}},
        {"window": {"width": 50, "height": 100000}}, {"window": {"width": 800}}, {"window": 5}, {"window": {"title": 7}},
        {"window": {"width": 1e38, "height": -5, "minWidth": 1e39, "minHeight": 2}},
        {"updates": {"endpoint": "https://u.example.test/feed.json", "publicKey": key}},
        {"updates": {"endpoint": "https://u.example.test/feed.json", "publicKey": key, "channel": "beta",
                     "policy": "automatic"}},
        {"updates": {"endpoint": "http://u.example.test/feed.json", "publicKey": key}},
        {"updates": {"endpoint": "http://127.0.0.1:8080/feed.json", "publicKey": key}},
        {"updates": {"endpoint": "https://u.example.test/", "publicKey": "AB" * 32}},
        {"updates": {"endpoint": "https://u.example.test/", "publicKey": key, "policy": "sometimes"}},
        {"updates": {"endpoint": "https://u.example.test/", "publicKey": key, "extra": 1}},
        {"updates": {"publicKey": key}}, {"updates": "x"}, {"updates": None}, {"updates": {}},
        {"updates": {"endpoint": 5, "publicKey": key}}, {"version": 1.5, "build": True},
    ]
    roots = []
    for index, document in enumerate(documents):
        root = os.path.join(directory, f"m{index}")
        os.makedirs(root, exist_ok=True)
        with open(os.path.join(root, "pam-desktop.json"), "w") as handle:
            handle.write(json.dumps(document))
        roots.append(root)
    for index, text in enumerate(["{", "[]", "", "null", '{"id":"a","id":"dev.pam.b"}', "\xff"]):
        root = os.path.join(directory, f"raw{index}")
        os.makedirs(root, exist_ok=True)
        with open(os.path.join(root, "pam-desktop.json"), "w") as handle:
            handle.write(text)
        roots.append(root)
    roots.append(os.path.join(directory, "none"))
    return roots


def main():
    os.makedirs(WORK, exist_ok=True)
    compare("json:value", ["json", "value"], json_cases())
    releases = release_cases()
    compare("json:release", ["json", "release"], releases)
    compare("json:signed", ["json", "signed"], signed_cases(releases))
    compare("json:transaction", ["json", "transaction"], transaction_cases())
    compare("floats", ["floats"], float_cases())
    compare("wiremap", ["wiremap"], wiremap_cases())
    if not ONLY or "sqlite" in ONLY:
        for side in ("rust", "c"):
            shutil.rmtree(f"{WORK}/sqlite-{side}", ignore_errors=True)
        compare("sqlite", [], sqlite_trace(), rust_arguments=["trace", "sqlite", f"{WORK}/sqlite-rust"],
                c_arguments=["trace", "sqlite", f"{WORK}/sqlite-c"])
    if not ONLY or "secure" in ONLY:
        for side in ("rust", "c"):
            shutil.rmtree(f"{WORK}/secure-{side}", ignore_errors=True)
        compare("secure", [], secure_trace(), rust_arguments=["trace", "secure-file", f"{WORK}/secure-rust"],
                c_arguments=["trace", "secure-file", f"{WORK}/secure-c"])
    secure_interop()
    apply_scenarios()
    compare("versions", ["versions"], version_cases())
    if not ONLY or "feed" in ONLY:
        public, cases, keys = feed_cases()
        compare("feed", ["feed", public], cases)
        for key in keys:
            compare(f"feed:{key[:8]}", ["feed", key], cases[:2])
    if not ONLY or "freshness" in ONLY:
        for side in ("rust", "c"):
            shutil.rmtree(f"{WORK}/fresh-{side}", ignore_errors=True)
        template = freshness_cases([f"{WORK}/fresh-rust", f"{WORK}/fresh-c"])
        if not ONLY or "freshness" in ONLY:
            rust = run(RUST, ["freshness", "1500"], [t.replace("{DIR}", f"{WORK}/fresh-rust") for t in template])
            c = run(C, ["freshness", "1500"], [t.replace("{DIR}", f"{WORK}/fresh-c") for t in template])
            passed = sum(1 for a, b in zip(rust, c) if a == b)
            first = next((f"case {i}: {template[i][-40:]}\n    rust: {a}\n    c:    {b}"
                          for i, (a, b) in enumerate(zip(rust, c)) if a != b), None)
            results.append(("freshness", passed, len(template), first))
            print(f"freshness: {passed}/{len(template)}" + (f"\n  first divergence {first}" if first else ""))
    files = archives(f"{WORK}/archives")
    extract_compare("extract", "extract", files)
    pam_files, pam_root = pam_archives(f"{WORK}/pam-archives")
    extract_compare("pam-extract", "pam-extract", pam_files, pam_root)
    compare("bundle", ["bundle"], bundle_cases(f"{WORK}/bundles"))
    compare("apply-options", ["apply-options"], apply_option_cases())
    compare("authorize", ["authorize"], authorize_cases())
    if not ONLY or "manifest" in ONLY:
        compare("manifest", ["manifest"], manifest_cases(f"{WORK}/manifests"))
    compare("paths", ["paths"], [f"{i} {p}" for i in ["dev.pam.app", "bad", "a.b", "x" * 300 + ".y", "é.x"]
                                 for p in ["/tmp/project", "relative/dir"]])
    compare("affirmative", ["affirmative"], affirmative_cases())
    websocket_section()
    network_section()
    if not ONLY or "identity" in ONLY:
        compare("identity", ["identity"], identity_cases(f"{WORK}/identity"))
    compare("release-tag", ["release-tag"], ["v1.2.3", "1.2.3", "v1.2", "v01.2.3", "v1.2.3-rc.1", "v1.2.3-rc.01",
                                             "v1.2.3+b", "v1.2.3-", "v1.2.3-a..b", "v0.0.0", "v" + "1" * 70,
                                             "v1.2.3-x-y", "v1.2.3-é"])
    compare("set-default", ["set-default"], dev_link_cases())
    compare("exec-arg", ["exec-arg"], [hexs(t) for t in ["/a path/app\"$x", "plain", "%u`\\", "é"]])
    passed = sum(r[1] for r in results)
    total = sum(r[2] for r in results)
    print(f"TOTAL {passed}/{total}")
    return 0 if passed == total else 1


sys.exit(main())
