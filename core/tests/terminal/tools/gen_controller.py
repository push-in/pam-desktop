#!/usr/bin/env python3
"""Seeded .ctl scripts for the Terminals controller parity check.

    python3 gen_controller.py SEED [OPS] > script.ctl

Each script builds a small tree with a few Terminal nodes on a few hub
channels and then drives them with a random mix of property and layout
changes, output (escape sequences included), exits, timers, focus, pointer,
wheel, keys, text and pastes. The same script runs on the Rust controller
(recorder `terminals`) and on the C port (`terminals_driver`)."""
import random
import sys

KEYS = ["a", "Z", "1", " ", "Enter", "Escape", "Tab", "Backspace", "Delete", "ArrowUp", "ArrowDown",
        "ArrowLeft", "ArrowRight", "Home", "End", "PageUp", "PageDown", "Insert", "F1", "F5", "F12",
        "c", "C", "v", "V", "Shift", "Control", "Dead", "\\xc3\\xa9", "Unidentified"]
MODS = ["-", "s", "c", "a", "m", "cs", "ca", "sm", "csa", "csm"]
FAMILIES = ["Mono", "Fira\\sCode", "x"]
WORDS = ["hello", "ls", "\\xc3\\xa9t\\xc3\\xa9", "\\xe4\\xb8\\xad\\xe6\\x96\\x87", "tab\\there", "a b"]
SEQUENCES = [
    "\\r\\n", "\\e[31m", "\\e[0m", "\\e[1;4m", "\\e[7m", "\\e[38;5;200m", "\\e[48;2;1;2;3m",
    "\\e[2J", "\\e[H", "\\e[5;3H", "\\e[K", "\\e[?25l", "\\e[?25h", "\\e[?1049h", "\\e[?1049l",
    "\\e[?1007h", "\\e[?1007l", "\\e[?1h", "\\e[?1l", "\\e[?2004h", "\\e[?2004l", "\\e]0;title\\a",
    "\\e]2;\\xc3\\xa9\\e\\\\", "\\e]0;\\a", "\\a", "\\e[18t", "\\e[14t", "\\e]10;?\\a", "\\e]11;?\\a",
    "\\e]12;?\\a", "\\e]4;3;?\\a", "\\e[6n", "\\e[c", "\\e[3q", "\\e[2 q", "\\e[?1004h", "\\e[S", "\\e[T",
    "\\e[3L", "\\e[2M", "\\e[@", "\\e[P", "\\e#8", "\\ec", "\\e[?7l", "\\e[?7h", "\\e[r", "\\e[2;4r",
]


def width(rng):
    # Mostly two or more cells wide: a one-column grid with a wide character
    # makes alacritty panic or loop (docs/terminal.md, Deviations).
    return rng.randint(0, 150) if rng.random() < 0.1 else rng.randint(150, 500)


def output_bytes(rng):
    parts = []
    for _ in range(rng.randint(1, 8)):
        roll = rng.random()
        if roll < 0.45:
            parts.append(rng.choice(SEQUENCES))
        elif roll < 0.85:
            parts.append(rng.choice(WORDS))
        else:
            parts.append("".join(rng.choice("abcxyz0123456789") for _ in range(rng.randint(10, 120))))
    if rng.random() < 0.1:  # a lot of lines: scrollback
        parts.append("line\\r\\n" * rng.randint(5, 60))
    return "".join(parts)


def main():
    seed = int(sys.argv[1])
    ops = int(sys.argv[2]) if len(sys.argv) > 2 else 120
    rng = random.Random(seed)
    out = [f"# seed {seed}"]
    channels = [f"ch{i}" for i in range(rng.randint(1, 3))]
    live = set()
    terminals = []
    next_id = 10
    now = 0
    out.append("root 1")
    out.append("create 1 0 View")
    out.append("layout 1 0 0 800 600")
    if rng.random() < 0.3:
        out.append(f"scale {rng.choice(['1', '1.5', '2', '1.25'])}")

    def register(name):
        out.append(f"register {name}")
        live.add(name)

    def new_terminal():
        nonlocal next_id
        ident = next_id
        next_id += 1
        parent = 1
        if rng.random() < 0.3:  # inside a wrapper view, to exercise hit walking
            out.append(f"create {ident} 1 View")
            out.append(f"layout {ident} {rng.randint(0, 100)} {rng.randint(0, 100)} 500 400")
            parent = ident
            ident = next_id
            next_id += 1
        out.append(f"create {ident} {parent} Terminal")
        out.append(f"prop {ident} 2044 s {rng.choice(channels + ['', 'missing'])}")
        out.append(f"layout {ident} {rng.randint(0, 60)} {rng.randint(0, 60)} {width(rng)} {rng.randint(0, 300)}")
        for key in (2049, 2050, 2051, 2052):
            if rng.random() < 0.8:
                out.append(f"prop {ident} {key} b 1")
        terminals.append(ident)

    for name in channels:
        if rng.random() < 0.8:
            register(name)
            if rng.random() < 0.5:
                out.append(f"output {name} {output_bytes(rng)}")
    for _ in range(rng.randint(1, 3)):
        new_terminal()
    out.append("settle")

    for _ in range(ops):
        roll = rng.random()
        target = rng.choice(terminals) if terminals else 0
        name = rng.choice(channels)
        if roll < 0.16:
            if name in live:
                out.append(f"output {name} {output_bytes(rng)}")
            else:
                register(name)
        elif roll < 0.24:
            out.append("deliver")
        elif roll < 0.32:
            now += rng.choice([1, 5, 10, 16, 17, 40, 80, 81, 200])
            out.append(f"time {now}")
        elif roll < 0.40:
            out.append("evaluate")
        elif roll < 0.50:
            choice = rng.random()
            if choice < 0.15:
                out.append(f"prop {target} 12 f {rng.choice(['13', '3', '200', '9.5', '-1', '20'])}")
            elif choice < 0.25:
                out.append(f"prop {target} 90 f {rng.choice(['0', '1.2', '3', '18', '-2'])}")
            elif choice < 0.33:
                out.append(f"prop {target} 136 s {rng.choice(FAMILIES)}")
            elif choice < 0.45:
                key = rng.choice([8, 29, 30, 104, 105, 106, 107])
                out.append(f"prop {target} {key} f {rng.choice(['0', '4', '12.5', '-3', '50'])}")
            elif choice < 0.55:
                key = rng.choice([10, 11, 2047, 2048])
                out.append(f"prop {target} {key} i {rng.randint(0, 0xFFFFFFFF)}")
            elif choice < 0.62:
                pal = ",".join(f"#{rng.randint(0, 0xFFFFFF):06x}" for _ in range(rng.randint(0, 18)))
                out.append(f"prop {target} 2045 s {rng.choice([pal, 'junk', ''])}")
            elif choice < 0.72:
                out.append(f"prop {target} 2046 i {rng.choice([0, 10, 5000, 200000, -5])}")
            elif choice < 0.82:
                out.append(f"prop {target} 2044 s {rng.choice(channels + ['', 'missing'])}")
            elif choice < 0.88:
                out.append(f"prop {target} 13 b {rng.randint(0, 1)}")
            elif choice < 0.94:
                out.append(f"prop {target} 57 b {rng.choice([0, 1, 1])}")
            else:
                out.append(f"prop {target} {rng.choice([2049, 2050, 2051, 2052])} -")
            if rng.random() < 0.7:
                out.append("settle")
        elif roll < 0.56:
            out.append(f"layout {target} {rng.randint(0, 60)} {rng.randint(0, 60)} {width(rng)} {rng.randint(0, 400)}")
            out.append("settle")
        elif roll < 0.60:
            if name in live and rng.random() < 0.6:
                status = rng.choice(["0", "1", "-9", ""])
                out.append(f"exit {name} {status}".rstrip())
                live.discard(name)
            elif name not in live:
                register(name)
        elif roll < 0.64:
            out.append(f"focus {target} {rng.randint(0, 1)}")
        elif roll < 0.74:
            phase = rng.choice(["down", "down", "move", "move", "up", "cancel", "leave"])
            out.append(f"pointer {phase} {rng.uniform(-10, 500):.2f} {rng.uniform(-10, 400):.2f} "
                       f"{rng.choice([0, 0, 0, 1, 2])} {rng.choice([0, 1, 1, 2, 3, 4])}")
        elif roll < 0.79:
            out.append(f"wheel {rng.uniform(0, 400):.2f} {rng.uniform(0, 300):.2f} 0 {rng.uniform(-200, 200):.2f}")
        elif roll < 0.89:
            key = rng.choice(KEYS)
            flag = " -" if rng.random() < 0.05 else ""
            out.append(f"key {key} {rng.choice(MODS)} {rng.choice([1, 1, 1, 0])}{flag}")
        elif roll < 0.92:
            out.append(f"text {target} {rng.choice(WORDS + [''])}")
        elif roll < 0.94:
            out.append(f"paste {name} {rng.randint(0, 1)} {rng.choice(WORDS)}\\r\\nx\\e[201~y")
        elif roll < 0.96:
            if terminals and rng.random() < 0.5:
                out.append(f"remove {target}")
                terminals.remove(target)
            else:
                new_terminal()
            out.append("settle")
        else:
            out.append(f"grid {target}")
    print("\n".join(out))


if __name__ == "__main__":
    main()
