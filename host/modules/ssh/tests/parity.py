#!/usr/bin/env python3
"""Runs one scenario through the C module (tests/ssh_parity_driver.c) and the
Rust module (a parity_driver test in a scratch copy of the crate) against the
same OpenSSH server, and compares what PHP would see: replies, failure
messages, events, shell output and SFTP results.

    python3 parity.py <keys dir> <port> <transcripts dir> -- <c driver> -- <rust driver...>

Volatile values are normalized: ids (uuids) by order of appearance, forward
ports, mtimes, progress counts. Exit status 1 when the transcripts differ."""

import json
import os
import queue
import struct
import subprocess
import sys
import threading
import time

PASSWORD = "pam-test-pass"
UUID_LENGTH = 36


# ---- WireMap ----------------------------------------------------------------------

def encode(fields):
    out = bytearray(struct.pack("<H", len(fields)))
    for key in sorted(fields):
        value = fields[key]
        k = key.encode()
        out += struct.pack("<H", len(k)) + k
        if isinstance(value, bool):
            out += b"\x04" + (b"\x01" if value else b"\x00")
        elif isinstance(value, int):
            out += b"\x02" + struct.pack("<q", value)
        elif isinstance(value, float):
            out += b"\x03" + struct.pack("<d", value)
        elif isinstance(value, (bytes, bytearray)):
            out += b"\x05" + struct.pack("<I", len(value)) + bytes(value)
        else:
            t = str(value).encode()
            out += b"\x01" + struct.pack("<I", len(t)) + t
    return bytes(out)


def decode(data):
    if not data:
        return {}
    (count,) = struct.unpack_from("<H", data, 0)
    at = 2
    out = {}
    for _ in range(count):
        (n,) = struct.unpack_from("<H", data, at)
        at += 2
        key = data[at:at + n].decode()
        at += n
        tag = data[at]
        at += 1
        if tag == 1 or tag == 5:
            (n,) = struct.unpack_from("<I", data, at)
            at += 4
            raw = data[at:at + n]
            at += n
            out[key] = raw.decode() if tag == 1 else raw
        elif tag == 2:
            (out[key],) = struct.unpack_from("<q", data, at)
            at += 8
        elif tag == 3:
            (out[key],) = struct.unpack_from("<d", data, at)
            at += 8
        elif tag == 4:
            out[key] = data[at] != 0
            at += 1
    return out


# ---- a driver process ---------------------------------------------------------------

class Driver:
    def __init__(self, command):
        self.process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                        stderr=subprocess.DEVNULL)
        self.seq = 0
        self.answers = {}
        self.hub = {}
        self.lock = threading.Condition()
        threading.Thread(target=self._read, daemon=True).start()

    def _read(self):
        for raw in self.process.stdout:
            line = raw.decode(errors="replace").rstrip("\n")
            if not line.startswith("@@ "):
                continue
            parts = line[3:].split(" ")
            with self.lock:
                if parts[0] == "-" and parts[1] == "hubout":
                    self.hub.setdefault(parts[2], bytearray()).extend(bytes.fromhex(parts[3]))
                else:
                    self.answers[parts[0]] = parts[1:]
                self.lock.notify_all()

    def _send(self, *words):
        self.seq += 1
        seq = str(self.seq)
        self.process.stdin.write((" ".join([seq, *words]) + "\n").encode())
        self.process.stdin.flush()
        return seq

    def wait(self, seq, timeout):
        deadline = time.time() + timeout
        with self.lock:
            while seq not in self.answers:
                left = deadline - time.time()
                if left <= 0:
                    return None
                self.lock.wait(left)
            return self.answers.pop(seq)

    def send(self, method, fields):
        return self._send("call", method, encode(fields).hex())

    def call(self, method, fields, timeout=60):
        answer = self.wait(self.send(method, fields), timeout)
        if answer is None:
            return ("no-answer", None)
        if answer[0] == "dropped":
            return ("dropped", None)
        status, payload = int(answer[1]), bytes.fromhex(answer[2] if len(answer) > 2 else "")
        if status == 1:
            return ("ok", decode(payload))
        return ("fail", payload.decode(errors="replace"))

    def command(self, *words, timeout=10):
        return self.wait(self._send(*words), timeout)

    def hub_output(self, channel):
        with self.lock:
            return bytes(self.hub.get(channel, b""))

    def close(self):
        try:
            self.process.stdin.close()
        except OSError:
            pass
        try:
            self.process.wait(timeout=30)
        except subprocess.TimeoutExpired:
            self.process.kill()  # the exact child started here
            self.process.wait()


class Pump:
    """A session's events, keeping a parked next across timeouts."""

    def __init__(self, driver, session):
        self.driver, self.session, self.pending = driver, session, None

    def next(self, timeout):
        if self.pending is None:
            self.pending = self.driver.send("next", {"id": self.session})
        answer = self.driver.wait(self.pending, timeout)
        if answer is None:
            return None
        self.pending = None
        if answer[0] == "dropped":
            return {"dropped": True}
        status, payload = int(answer[1]), bytes.fromhex(answer[2] if len(answer) > 2 else "")
        if status != 1:
            return {"failure": payload.decode(errors="replace")}
        return decode(payload)

    def until(self, done, timeout=30):
        seen = []
        deadline = time.time() + timeout
        while time.time() < deadline:
            event = self.next(0.2)
            if event is None:
                continue
            seen.append(event)
            if done(event) or "failure" in event or "dropped" in event:
                return seen
        seen.append({"timeout": True})
        return seen

    def drain(self, quiet=0.5):
        seen = []
        while True:
            event = self.next(quiet)
            if event is None:
                return seen
            seen.append(event)


# ---- the scenario -----------------------------------------------------------------------

def scenario(d, keys, port, record):
    """Runs everything; `record(label, value)` keeps what must be equal and
    `record(label, value, strict=False)` what may differ by timing."""
    connect = lambda **extra: {"host": "127.0.0.1", "port": port, "username": "pam", **extra}

    # Validation, no network.
    record("connect without host", d.call("connect", {"username": "a", "password": "b"}))
    record("connect bad port", d.call("connect", connect(password="x", port=0)))
    record("connect bad host", d.call("connect", {"host": "-oProxy", "username": "a", "password": "b"}))
    record("connect bracket host", d.call("connect", {"host": "[]", "username": "a", "password": "b"}))
    record("connect control username", d.call("connect", connect(username="a\tb", password="x")))
    record("connect no secret", d.call("connect", connect()))
    record("connect bad fingerprint", d.call("connect", connect(password="x", expectedFingerprint="SHA256:a b")))
    record("connect timeout range", d.call("connect", connect(password="x", timeoutMs=999)))
    record("connect keepalive range", d.call("connect", connect(password="x", keepaliveSeconds=3601)))
    record("connect float port", d.call("connect", connect(password="x", port=float(port))))
    record("exec no id", d.call("exec", {"command": "true"}))
    record("unknown method", d.call("nope", {}))
    record("unknown sftp method", d.call("sftpNope", {"id": "x"}))
    record("cancel unknown", d.call("sftpCancel", {"transfer": "x"}))
    record("forwardStop unknown", d.call("forwardStop", {"forward": "x"}))
    record("shellWrite unknown", d.call("shellWrite", {"channel": "x", "bytes": b"a"}))
    record("shellResize unknown", d.call("shellResize", {"channel": "x", "cols": 10, "rows": 10}))
    record("shellClose unknown", d.call("shellClose", {"channel": "x"}))
    record("next unknown", d.call("next", {"id": "x"}))
    record("disconnect unknown", d.call("disconnect", {"id": "x"}))
    record("bad payload", d.call("exec", {"id": 5}))

    # Connection failures.
    record("refused", d.call("connect", {"host": "127.0.0.1", "port": 1, "username": "a", "password": "b"}))
    record("unknown host", d.call("connect", {"host": "no-such-host.invalid", "username": "a", "password": "b"}))
    record("wrong password", d.call("connect", connect(password="wrong")))
    status, first = d.call("connect", connect(password=PASSWORD))
    record("password connect", (status, sorted(first) if isinstance(first, dict) else first))
    fingerprint = first["fingerprint"]
    record("fingerprint", (len(fingerprint), first["algorithm"]))
    record("mismatch", d.call("connect", connect(password=PASSWORD, expectedFingerprint="A" * 43)))
    record("disconnect first", d.call("disconnect", {"id": first["id"]}))

    # Every key format.
    for line in open(os.path.join(keys, "keys.txt")):
        name, passphrase, _ = line.strip().split(" ", 2)
        extra = {"privateKey": open(os.path.join(keys, name)).read()}
        if passphrase != "-":
            extra["passphrase"] = passphrase
        status, result = d.call("connect", connect(**extra))
        if status == "ok":
            record(f"key {name} {passphrase}", (status, result["fingerprint"] == fingerprint))
            d.call("disconnect", {"id": result["id"]})
        else:
            record(f"key {name} {passphrase}", (status, result))

    key = open(os.path.join(keys, "id_ed25519")).read()
    status, keyed = d.call("connect", connect(privateKey=key, expectedFingerprint="SHA256:" + fingerprint + "="))
    record("keyed connect", status)
    sid = keyed["id"]
    pump = Pump(d, sid)
    s = lambda **extra: {"id": sid, **extra}

    # exec
    record("exec", d.call("exec", s(command="echo hi; echo err >&2; exit 3")))
    record("exec signal", d.call("exec", s(command="kill -9 $$")))
    record("exec cap", d.call("exec", s(command="head -c 100000 /dev/zero", maxBytes=10)))
    record("exec big", d.call("exec", s(command="seq 1 40000")))
    record("exec timeout", d.call("exec", s(command="sleep 5", timeoutMs=300)))
    record("exec empty", d.call("exec", s(command="")))
    record("exec bad max", d.call("exec", s(command="true", maxBytes=0)))
    record("exec stdin closed", d.call("exec", s(command="cat; echo done")))

    # SFTP
    status, home = d.call("sftpRealpath", s(path="~"))
    record("realpath", (status, home))
    home = home["path"]
    base = home + "/pam-parity"
    d.call("exec", s(command=f"chmod -R u+rwx {base} 2>/dev/null; rm -rf {base}"))
    record("realpath relative", d.call("sftpRealpath", s(path="~/pam-parity/../x")))
    stat = lambda result: (result[0], {k: v for k, v in result[1].items() if k != "mtime"}
                           if isinstance(result[1], dict) else result[1])
    record("mkdir", d.call("sftpMkdir", s(path=base)))
    record("mkdir again", d.call("sftpMkdir", s(path=base)))
    record("mkdir mode", d.call("sftpMkdir", s(path=base + "/m", mode=0o700)))
    record("stat mode dir", stat(d.call("sftpStat", s(path=base + "/m"))))
    content = bytes(i % 256 for i in range(100000))
    record("write", d.call("sftpWrite", s(path=base + "/a.bin", bytes=content, mode=0o640)))
    record("write empty", d.call("sftpWrite", s(path=base + "/empty", bytes=b"")))
    record("write text", d.call("sftpWrite", s(path=base + "/t.txt", bytes="héllo")))
    record("write to dir", d.call("sftpWrite", s(path=base, bytes=b"x")))
    record("write missing dir", d.call("sftpWrite", s(path=base + "/no/x", bytes=b"x")))
    record("read", d.call("sftpRead", s(path=base + "/a.bin")))
    record("read partial", d.call("sftpRead", s(path=base + "/a.bin", maxBytes=1000)))
    record("read exact", d.call("sftpRead", s(path=base + "/a.bin", maxBytes=100000)))
    record("read empty", d.call("sftpRead", s(path=base + "/empty")))
    record("read missing", d.call("sftpRead", s(path=base + "/missing")))
    record("read dir", d.call("sftpRead", s(path=base)))
    record("read too large", d.call("sftpRead", s(path=base, maxBytes=960 * 1024 + 1)))
    d.call("exec", s(command=f"ln -s a.bin {base}/link; chmod 0 {base}/m"))
    record("stat", stat(d.call("sftpStat", s(path=base + "/a.bin"))))
    record("stat link", stat(d.call("sftpStat", s(path=base + "/link"))))
    record("lstat link", stat(d.call("sftpStat", s(path=base + "/link", noFollow=True))))
    record("stat root", stat(d.call("sftpStat", s(path="/"))))
    record("stat trailing slash", stat(d.call("sftpStat", s(path=base + "/"))))
    record("stat missing", d.call("sftpStat", s(path=base + "/missing")))
    record("list denied", d.call("sftpList", s(path=base + "/m")))
    record("list root denied", d.call("sftpList", s(path="/root")))
    record("rename", d.call("sftpRename", s(**{"from": base + "/t.txt", "to": base + "/u.txt"})))
    record("rename onto existing", d.call("sftpRename", s(**{"from": base + "/u.txt", "to": base + "/a.bin"})))
    record("rename missing", d.call("sftpRename", s(**{"from": base + "/zz", "to": base + "/yy"})))
    status, listing = d.call("sftpList", s(path=base))
    entries = json.loads(listing["entries"]) if status == "ok" else listing
    if status == "ok":
        for entry in entries:
            entry["mtime"] = "<mtime>" if entry["mtime"] is not None else None
        entries.sort(key=lambda entry: entry["name"])
        record("list", (status, listing["count"], listing["truncated"], entries))
    else:
        record("list", (status, listing))
    record("list raw json form", (listing["entries"][:9] if status == "ok" else None))
    d.call("exec", s(command=f"mkdir -p {base}/big && cd {base}/big && for i in $(seq 1 5200); do : > f$i; done"))
    status, listing = d.call("sftpList", s(path=base + "/big"))
    record("list truncated", (status, listing["count"], listing["truncated"], len(listing["entries"])))
    record("remove dir non-recursive", d.call("sftpRemove", s(path=base + "/big")))
    record("remove missing", d.call("sftpRemove", s(path=base + "/missing")))
    record("remove file", d.call("sftpRemove", s(path=base + "/u.txt")))
    record("remove link", d.call("sftpRemove", s(path=base + "/link")))

    # Transfers.
    local = os.path.join(os.environ.get("TMPDIR", "/tmp"), f"pam-parity-{os.getpid()}")
    os.makedirs(local, exist_ok=True)
    big = bytes(((i * 2654435761) >> 13) & 0xFF for i in range(3 * 1024 * 1024))
    with open(os.path.join(local, "up.bin"), "wb") as f:
        f.write(big)

    def transfer(label, method, **fields):
        status, result = d.call(method, s(**fields))
        if status != "ok":
            record(label, (status, result))
            return
        events = pump.until(lambda e: e.get("kind") in (4, 5))
        last = events[-1]
        progress = [e for e in events if e.get("kind") == 3]
        record(label, (status, sorted(result), last.get("kind"), last.get("bytes"),
                       last.get("message"), last.get("transfer") == result["transfer"],
                       progress[:1], bool(progress) and all(p["total"] == progress[0]["total"] for p in progress)))

    transfer("upload", "sftpUpload", localPath=local + "/up.bin", remotePath=base + "/big.bin")
    transfer("download", "sftpDownload", remotePath=base + "/big.bin", localPath=local + "/down.bin")
    record("download content", open(local + "/down.bin", "rb").read() == big)
    record("no part", os.path.exists(local + "/down.bin.part"))
    transfer("download missing", "sftpDownload", remotePath=base + "/nope", localPath=local + "/nope")
    record("no part missing", os.path.exists(local + "/nope.part"))
    transfer("upload missing local", "sftpUpload", localPath=local + "/none", remotePath=base + "/x")
    transfer("upload relative", "sftpUpload", localPath="rel/x", remotePath=base + "/x")
    transfer("download to missing dir", "sftpDownload", remotePath=base + "/big.bin", localPath=local + "/no/dir/x")
    transfer("upload to missing remote dir", "sftpUpload", localPath=local + "/up.bin", remotePath=base + "/no/x")
    transfer("upload mode", "sftpUpload", localPath=local + "/up.bin", remotePath=base + "/mode.bin", mode=0o600)
    record("upload mode stat", stat(d.call("sftpStat", s(path=base + "/mode.bin")))[1].get("permissions"))
    transfer("upload empty", "sftpUpload", localPath=local + "/empty", remotePath=base + "/e") if open(local + "/empty", "wb").close() is None else None
    d.call("exec", s(command=f"head -c 300000000 /dev/zero > {base}/huge.bin"))
    status, started = d.call("sftpDownload", s(remotePath=base + "/huge.bin", localPath=local + "/huge.bin"))
    record("cancel reply", d.call("sftpCancel", {"transfer": started["transfer"]}))
    events = pump.until(lambda e: e.get("kind") in (4, 5))
    record("cancelled", (events[-1].get("kind"), events[-1].get("message")), strict=False)
    record("cancelled no part", os.path.exists(local + "/huge.bin.part") or os.path.exists(local + "/huge.bin"), strict=False)
    record("cancel after end", d.call("sftpCancel", {"transfer": started["transfer"]}))
    for name in os.listdir(local):
        os.remove(os.path.join(local, name))
    os.rmdir(local)
    record("remove recursive denied", d.call("sftpRemove", s(path=base, recursive=True)))
    d.call("exec", s(command=f"chmod 700 {base}/m"))
    record("remove recursive", d.call("sftpRemove", s(path=base, recursive=True)))
    record("stat removed", d.call("sftpStat", s(path=base)))

    # Forwards.
    record("forward wide", d.call("forwardLocal", s(bindPort=0, remoteHost="127.0.0.1", remotePort=22, bindHost="0.0.0.0")))
    record("forward bad bind", d.call("forwardLocal", s(bindPort=0, remoteHost="127.0.0.1", remotePort=22, bindHost="example.test")))
    record("forward bad remote", d.call("forwardLocal", s(bindPort=0, remoteHost="a b", remotePort=22)))
    record("forward no port", d.call("forwardLocal", s(bindPort=0, remoteHost="127.0.0.1")))
    status, opened = d.call("forwardLocal", s(bindPort=0, remoteHost="127.0.0.1", remotePort=22))
    record("forward open", (status, sorted(opened)))
    fport = opened["port"]
    events = pump.until(lambda e: e.get("kind") == 6)
    record("forward opened event", (events[-1].get("kind"), events[-1].get("port") == fport))
    import socket
    sock = socket.create_connection(("127.0.0.1", fport), 5)
    sock.settimeout(10)
    banner = b""
    while len(banner) < 8:
        chunk = sock.recv(8 - len(banner))
        if not chunk:
            break
        banner += chunk
    record("forward banner", banner)
    sock.close()
    events = pump.until(lambda e: e.get("kind") == 8 and e.get("connections") == 0)
    record("forward counts", [(e.get("kind"), e.get("connections"), e.get("failures")) for e in events if e.get("kind") == 8])
    status, closed = d.call("forwardLocal", s(bindPort=0, remoteHost="127.0.0.1", remotePort=1))
    pump.until(lambda e: e.get("kind") == 6)
    sock = socket.create_connection(("127.0.0.1", closed["port"]), 5)
    sock.settimeout(10)
    try:
        data = sock.recv(10)
    except OSError as error:
        data = type(error).__name__
    sock.close()
    record("forward to closed port", data)
    events = pump.until(lambda e: e.get("kind") == 8 and e.get("connections") == 0)
    record("forward closed counts", [(e.get("kind"), e.get("connections"), e.get("failures")) for e in events if e.get("kind") == 8])
    record("forward stop", d.call("forwardStop", {"forward": opened["forward"]}))
    record("forward stop closed", d.call("forwardStop", {"forward": closed["forward"]}))
    time.sleep(0.5)
    try:
        socket.create_connection(("127.0.0.1", fport), 2).close()
        refused = False
    except OSError:
        refused = True
    record("forward refused after stop", refused)
    record("forward stop again", d.call("forwardStop", {"forward": opened["forward"]}))

    # Shells.
    record("shell bad term", d.call("shellOpen", s(term="x y")))
    record("shell bad size", d.call("shellOpen", s(cols=0)))
    status, shell = d.call("shellOpen", s(cols=100, rows=30))
    record("shell open", (status, sorted(shell)))
    channel = shell["channel"]
    output = bytearray()

    def collect(needle):
        def done(event):
            if event.get("kind") == 1:
                output.extend(event["bytes"])
            return needle in output
        return done

    record("shell write", d.call("shellWrite", {"channel": channel, "bytes": b"echo pam-$((40+2))\n"}))
    pump.until(collect(b"pam-42\r\n$ "))
    record("shell resize", d.call("shellResize", {"channel": channel, "cols": 120, "rows": 40}))
    time.sleep(0.2)
    d.call("shellWrite", {"channel": channel, "bytes": b"stty size\n"})
    pump.until(collect(b"40 120\r\n$ "))
    record("shell output", bytes(output))
    record("shell write too large", d.call("shellWrite", {"channel": channel, "bytes": b"x" * (64 * 1024 + 1)}))
    record("shell resize too large", d.call("shellResize", {"channel": channel, "cols": 1001, "rows": 10}))
    pump.drain()
    answer = d.command("hubsub", channel)
    record("hub subscribe", (answer[1], len(answer) > 2 and len(answer[2]) > 0))
    record("hub write", d.command("hubwrite", channel, b"echo native-$((6*7))\n".hex()))
    deadline = time.time() + 10
    while time.time() < deadline and b"native-42\r\n$ " not in d.hub_output(channel):
        time.sleep(0.05)
    record("hub output", d.hub_output(channel))
    record("php quiet while subscribed", pump.next(0.5))
    record("hub busy", d.command("hubsub", channel)[1])
    d.command("hubunsub", channel)
    d.call("shellWrite", {"channel": channel, "bytes": b"exit 7\n"})
    events = pump.until(lambda e: e.get("kind") == 2)
    record("shell exit", [(e.get("kind"), e.get("exitCode"), e.get("channel") == channel) for e in events if e.get("kind") == 2])
    record("shell write after exit", d.call("shellWrite", {"channel": channel, "bytes": b"x"}))
    status, second = d.call("shellOpen", s())
    record("shell close", d.call("shellClose", {"channel": second["channel"]}))
    events = pump.until(lambda e: e.get("kind") == 2)
    record("shell closed exit", [(e.get("kind"), e.get("exitCode")) for e in events if e.get("kind") == 2])

    # Keepalive (session.rs: keepalive_max 3): with the server frozen, the
    # fourth silent interval ends the session. Needs PAM_SSH_TEST_CONTAINER,
    # the id of the throwaway container (paused and resumed by that id).
    container = os.environ.get("PAM_SSH_TEST_CONTAINER")
    if container:
        status, idle = d.call("connect", connect(password=PASSWORD, keepaliveSeconds=1))
        idle_pump = Pump(d, idle["id"])
        time.sleep(0.5)
        subprocess.run(["docker", "pause", container], check=True, capture_output=True)
        started = time.time()
        try:
            events = idle_pump.until(lambda e: e.get("kind") in (9, 10), timeout=20)
            took = time.time() - started
        finally:
            subprocess.run(["docker", "unpause", container], check=True, capture_output=True)
        record("keepalive end", [e for e in events if e.get("kind") in (9, 10)])
        record("keepalive seconds", round(took), strict=False)
        record("keepalive within 3..5.5 s", 3.0 <= took <= 5.5)
        d.call("disconnect", {"id": idle["id"]})

    # The end.
    record("next idle", pump.next(0.2))
    record("disconnect", d.call("disconnect", {"id": sid}))
    events = pump.until(lambda e: e.get("kind") in (9, 10))
    record("session end", [e for e in events if e.get("kind") in (9, 10)])
    record("next after end", d.call("next", {"id": sid}))
    record("exec after end", d.call("exec", s(command="true")))
    deadline = time.time() + 10
    stats = None
    while time.time() < deadline:
        stats = d.command("stats")
        if stats and stats[1] == "0":
            break
        time.sleep(0.1)
    record("stats", stats[1:] if stats else None)


# ---- normalization and comparison ------------------------------------------------------

def normalized(value, ids):
    if isinstance(value, dict):
        return {k: normalized(v, ids) for k, v in sorted(value.items())}
    if isinstance(value, (list, tuple)):
        return [normalized(v, ids) for v in value]
    if isinstance(value, (bytes, bytearray)):
        value = bytes(value)
        try:
            text = value.decode()
            return "b:" + normalized(text, ids)
        except UnicodeDecodeError:
            return "hex:" + value.hex()
    if isinstance(value, str):
        out = value
        for token in [t for t in _uuids(value)]:
            if token not in ids:
                ids[token] = f"<id{len(ids) + 1}>"
            out = out.replace(token, ids[token])
        return out
    return value


def _uuids(text):
    found = []
    for i in range(len(text) - UUID_LENGTH + 1):
        part = text[i:i + UUID_LENGTH]
        if (part[8] == part[13] == part[18] == part[23] == "-" and
                all(c in "0123456789abcdef-" for c in part)):
            found.append(part)
    return found


def run(command, keys, port):
    driver = Driver(command)
    transcript = []
    ids = {}

    def record(label, value, strict=True):
        transcript.append({"label": label, "strict": strict, "value": normalized(value, ids)})

    try:
        scenario(driver, keys, port, record)
    except Exception as error:  # the transcript so far is still compared
        transcript.append({"label": "scenario error", "strict": True, "value": repr(error)})
    finally:
        driver.close()
    return transcript


def main():
    args = sys.argv[1:]
    keys, port, out = args[0], int(args[1]), args[2]
    split = [i for i, a in enumerate(args) if a == "--"]
    c_command = args[split[0] + 1:split[1]]
    rust_command = args[split[1] + 1:]
    os.makedirs(out, exist_ok=True)
    c = run(c_command, keys, port)
    rust = run(rust_command, keys, port)
    for name, transcript in (("c", c), ("rust", rust)):
        with open(os.path.join(out, f"{name}.json"), "w") as f:
            json.dump(transcript, f, indent=1, ensure_ascii=False)
    same = strict = 0
    first = None
    differences = []
    for a, b in zip(c, rust):
        if a["label"] != b["label"]:
            differences.append((a["label"], "label", a["label"], b["label"]))
            break
        if a["value"] == b["value"]:
            same += 1
        elif a["strict"]:
            differences.append((a["label"], "strict", a["value"], b["value"]))
        else:
            differences.append((a["label"], "timing", a["value"], b["value"]))
        strict += 1
    if len(c) != len(rust):
        differences.append(("length", "strict", len(c), len(rust)))
    print(f"{same}/{max(len(c), len(rust))} steps identical")
    for label, kind, a, b in differences:
        print(f"[{kind}] {label}\n  c:    {json.dumps(a, ensure_ascii=False)[:600]}\n  rust: {json.dumps(b, ensure_ascii=False)[:600]}")
    return 1 if any(kind != "timing" for _, kind, _, _ in differences) else 0


if __name__ == "__main__":
    sys.exit(main())
