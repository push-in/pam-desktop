#!/usr/bin/env python3
"""Records what a program writes to a terminal: runs it in a pseudo
terminal of the given size (TERM=xterm-256color, HOME and XDG dirs in a
scratch directory so no user configuration is read or written), types the
given keys after the given delays and saves the raw output.

    python3 record_pty.py <out.bin> <cols> <rows> <home> <script.json>

script.json: {"argv": [...], "env": {...}, "steps": [[delay_s, "keys"], ...],
"timeout": seconds}. Keys use JSON escapes ("\\u001b" for ESC).
"""
import fcntl
import json
import os
import select
import signal
import struct
import subprocess
import sys
import termios
import time


def main():
    out_path, cols, rows, home, script_path = sys.argv[1:6]
    cols, rows = int(cols), int(rows)
    with open(script_path) as handle:
        script = json.load(handle)
    os.makedirs(home, exist_ok=True)
    master, slave = os.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, cols * 8, rows * 16))
    env = {
        "TERM": "xterm-256color",
        "HOME": home,
        "XDG_CONFIG_HOME": os.path.join(home, ".config"),
        "XDG_DATA_HOME": os.path.join(home, ".local/share"),
        "XDG_CACHE_HOME": os.path.join(home, ".cache"),
        "PATH": "/usr/local/bin:/usr/bin:/bin",
        "LANG": "C.UTF-8",
        "LC_ALL": "C.UTF-8",
        "COLUMNS": str(cols),
        "LINES": str(rows),
    }
    env.update(script.get("env", {}))

    def child_setup():
        os.setsid()
        fcntl.ioctl(0, termios.TIOCSCTTY, 0)

    process = subprocess.Popen(script["argv"], stdin=slave, stdout=slave, stderr=slave, env=env, cwd=home,
                               preexec_fn=child_setup, close_fds=True)
    os.close(slave)
    output = bytearray()
    steps = list(script.get("steps", []))
    deadline = time.monotonic() + script.get("timeout", 20)
    next_at = time.monotonic() + (steps[0][0] if steps else 0)
    while True:
        now = time.monotonic()
        if steps and now >= next_at:
            os.write(master, steps.pop(0)[1].encode("utf-8"))
            next_at = now + (steps[0][0] if steps else 0)
        wait = max(0.0, min(0.05, next_at - now)) if steps else 0.05
        ready, _, _ = select.select([master], [], [], wait)
        if ready:
            try:
                chunk = os.read(master, 65536)
            except OSError:
                break
            if not chunk:
                break
            output += chunk
        elif process.poll() is not None and not steps:
            break
        if time.monotonic() > deadline:
            process.send_signal(signal.SIGTERM)  # only the child started here
            break
    try:
        process.wait(timeout=5)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait()
    os.close(master)
    with open(out_path, "wb") as handle:
        handle.write(output)
    print(f"{out_path}: {len(output)} bytes, exit {process.returncode}")


if __name__ == "__main__":
    main()
