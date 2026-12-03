#!/usr/bin/env python3
"""Seeded differential fuzz: writes random cases (random byte streams built
from escape-sequence pieces, random chunking, resizes, scrolls, selections
and paints) into <dir> and compares the Rust recorder with the C driver.

    python3 fuzz_diff.py <recorder> <driver> <dir> <first_seed> <count>

Prints the seeds whose outputs differ; the failing case stays in <dir>.
"""
import os
import random
import resource
import subprocess
import sys

PIECES = [
    b"\x1b[", b"\x1b]", b"\x1bP", b"\x1b", b"\x07", b"\x1b\\", b";", b":", b"?", b"$p", b" q", b"m", b"H", b"J", b"K",
    b"r", b"h", b"l", b"@", b"P", b"X", b"L", b"M", b"S", b"T", b"A", b"B", b"C", b"D", b"E", b"F", b"G", b"d", b"b",
    b"g", b"Z", b"I", b"n", b"c", b"t", b"s", b"u", b"\x1b7", b"\x1b8", b"\x1bM", b"\x1bD", b"\x1bE", b"\x1bH", b"\x1bc",
    b"\x1b#8", b"\x1b(0", b"\x1b(B", b"\x1b)0", b"\x0e", b"\x0f", b"\r", b"\n", b"\t", b"\x08", b"\x0b", b"\x0c",
    b"\x7f", b"\x18", b"\x1a", b"\x00", b"\x9b", b"\x9c", b"\x85", b"\xc2", b"\xe4\xb8\xad", b"\xe4", b"\xb8",
    b"\xcc\x81", b"\xf0\x9f\x98\x80", b"\xf0\x9f", b"\xff", b"\xed\xa0\x80", b"\xc3\xa9",
    b"\x1b[?1049h", b"\x1b[?1049l", b"\x1b[?2026h", b"\x1b[?2026l", b"\x1b[?6h", b"\x1b[?6l", b"\x1b[?7l",
    b"\x1b[?7h", b"\x1b[4h", b"\x1b[4l", b"\x1b[?25l", b"\x1b[?25h", b"\x1b[20h", b"\x1b[20l", b"\x1b[3J",
    b"\x1b]0;", b"\x1b]2;", b"\x1b]4;", b"\x1b]8;;", b"\x1b]10;?", b"\x1b]11;", b"\x1b]12;?", b"\x1b]50;CursorShape=",
    b"\x1b]104", b"\x1b]110", b"rgb:", b"#", b"/", b"\x1b[22t", b"\x1b[23t", b"\x1b[38;5;", b"\x1b[48;2;", b"\x1b[58:2::",
    b"\x1b[4:3m", b"\x1b[0m", b"\x1b[1;31m", b"\x1b[7m",
]
WORDS = [b"hello", b"x", b"a b", b"   ", b"(foo)", b"[bar]", b"q,w", b"0123456789", b"http://e.x/y"]


def stream(rng, size):
    out = bytearray()
    while len(out) < size:
        roll = rng.random()
        if roll < 0.45:
            out += rng.choice(PIECES)
        elif roll < 0.75:
            out += str(rng.choice([0, 1, 2, 3, 5, 7, 9, 12, 25, 38, 48, 255, 1000, 65535, 99999])).encode()
        elif roll < 0.95:
            out += rng.choice(WORDS)
        else:
            out += bytes([rng.randrange(256)])
    return bytes(out)


def case(rng, directory, seed):
    lines = []
    cols, rows = rng.randint(1, 40), rng.randint(1, 15)
    lines.append(f"term {cols} {rows} {rng.choice([0, 3, 20, 100])}")
    for step in range(rng.randint(3, 12)):
        roll = rng.random()
        if roll < 0.5:
            name = f"f{seed}_{step}.bin"
            with open(os.path.join(directory, name), "wb") as handle:
                handle.write(stream(rng, rng.randint(1, 600)))
            chunk = rng.choice(["", " 1", " 2", " 3", " 7", " 64"])
            lines.append(f"feedfile {name}{chunk}")
        elif roll < 0.62:
            cols, rows = rng.randint(1, 40), rng.randint(1, 15)
            lines.append(f"resize {cols} {rows}")
        elif roll < 0.70:
            kind = rng.choice(["top", "bottom", "pageup", "pagedown", "delta"])
            lines.append(f"scroll delta {rng.randint(-20, 20)}" if kind == "delta" else f"scroll {kind}")
        elif roll < 0.82:
            ty = rng.choice(["simple", "block", "semantic", "lines"])
            # Points inside the grid, as the element's grid_point makes them.
            lines.append(f"select {ty} {rng.randint(-5, rows - 1)} {rng.randint(0, cols - 1)} {rng.choice('lr')}")
            if rng.random() < 0.7:
                lines.append(f"update {rng.randint(-5, rows - 1)} {rng.randint(0, cols - 1)} {rng.choice('lr')}")
        elif roll < 0.88:
            lines.append(f"focus {rng.randint(0, 1)}")
        elif roll < 0.94:
            lines.append("paint")
        else:
            lines.append("clearsel")
        lines.append("snap")
    lines.append("paint")
    path = os.path.join(directory, f"fuzz_{seed}.case")
    with open(path, "w") as handle:
        handle.write("\n".join(lines) + "\n")
    return path


def limit():
    # alacritty's resize loops can allocate until memory runs out (20 GB in
    # seconds on 03/12): cap every child at 2 GiB of address space.
    resource.setrlimit(resource.RLIMIT_AS, (2 << 30, 2 << 30))


def main():
    recorder, driver, directory, first, count = sys.argv[1:6]
    os.makedirs(directory, exist_ok=True)
    failed = panics = 0
    for seed in range(int(first), int(first) + int(count)):
        path = case(random.Random(seed), directory, seed)
        c = subprocess.run([driver, path], capture_output=True, timeout=60, preexec_fn=limit)
        try:
            rust = subprocess.run([recorder, path], capture_output=True, timeout=20, preexec_fn=limit)
        except subprocess.TimeoutExpired:
            panics += 1
            print(f"seed {seed}: rust never returns, C exit {c.returncode}: {path}")
            continue
        if rust.returncode < 0 and c.returncode == 0:
            # alacritty ran out of the 2 GiB cap (allocation failure aborts).
            panics += 1
            print(f"seed {seed}: rust exhausts memory (signal {-rust.returncode}), C defined: {path}")
            continue
        if rust.returncode == 101 and c.returncode == 0:
            # alacritty panicked; the C port must stay defined. Same output
            # up to the op that panicked.
            panics += 1
            where = next((l for l in rust.stderr.decode(errors="replace").splitlines() if "panicked at" in l), "")
            print(f"seed {seed}: rust panics ({where.split('panicked at ')[-1]}), C defined: {path}")
            continue
        if rust.returncode or c.returncode or rust.stdout != c.stdout:
            failed += 1
            print(f"seed {seed} differs (exit rust={rust.returncode} c={c.returncode}): {path}")
        else:
            for name in os.listdir(directory):
                if name.startswith(f"f{seed}_") or name == f"fuzz_{seed}.case":
                    os.remove(os.path.join(directory, name))
    print(f"{int(count) - failed - panics}/{count} seeds identical, {panics} where alacritty panics or hangs, {failed} differ")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
