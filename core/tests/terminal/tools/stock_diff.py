#!/usr/bin/env python3
"""Runs minimal sequences through the Rust terminal (alacritty_terminal,
via the recorder) and through stock libvterm (tools/stock_vterm.c) and
prints, for each, whether the screen text, cursor, title and replies agree.
The C port matches the Rust side on all of them (cases/*.case).

    python3 stock_diff.py <recorder> <stock_vterm> <scratch dir>
"""
import os
import re
import subprocess
import sys

REPROS = [
    ("raw C1 CSI byte", 10, 2, r"a\x9b31mb"),
    ("UTF-8 encoded C1 CSI", 10, 2, r"a\xc2\x9b31mb"),
    ("OSC ended by ESC + other byte", 10, 2, r"\e]0;title\eXabc"),
    ("private marker after a parameter", 10, 2, r"\e[1?mX"),
    ("CAN inside a CSI", 10, 2, r"\e[3\x18 1mX"),
    ("DEL in text", 10, 2, r"a\x7fb"),
    ("REP", 10, 2, r"x\e[3b"),
    ("invalid and truncated UTF-8", 10, 2, r"a\xffb\xe2\x82c\xed\xa0\x80d"),
    ("wide character at the last column", 5, 2, r"abcd\xe4\xb8\xad"),
    ("eight combining marks", 10, 2, r"e" + r"\xcc\x81" * 8 + "x"),
    ("soft hyphen and zero-width space", 10, 2, r"a\xc2\xadb\xe2\x80\x8bc"),
    ("emoji with skin tone", 10, 2, r"\xf0\x9f\x91\x8d\xf0\x9f\x8f\xbdx"),
    ("ED 1 with the cursor on line 1", 10, 3, r"top\r\nmid\e[1J"),
    ("alternate screen 47", 10, 2, r"main\e[?47h\r\nalt"),
    ("alternate screen 1049", 10, 2, r"main\e[?1049h\r\nalt"),
    ("synchronized update pending", 10, 2, r"\e[?2026hhidden"),
    ("title stack", 10, 2, r"\e]0;one\a\e[22t\e]0;two\a\e[23t"),
    ("title with trailing blanks", 10, 2, r"\e]0;  t  \a"),
    ("device attributes", 10, 2, r"\e[c\e[>c"),
    ("DECRQM of 2026 and 2004", 10, 2, r"\e[?2026$p\e[?2004$p"),
    ("window size reports", 10, 2, r"\e[14t\e[18t"),
    ("OSC 4 / 10 queries", 10, 2, r"\e]4;1;?\a\e]10;?\a"),
    ("DEC graphics", 10, 2, r"\e(0lqk\e(Bx"),
    ("tab stops cleared", 20, 2, r"\e[3ga\tb"),
    ("cursor past the right margin, then CUB", 5, 2, r"abcde\e[Dx"),
    ("ICH at the end of a line", 5, 2, r"abcde\e[1;3H\e[9@"),
    ("scroll region and IL", 6, 4, r"1\r\n2\r\n3\r\n4\e[2;3r\e[2;1H\e[L"),
    ("17 CSI parameters", 10, 2, r"\e[" + ";".join(["1"] * 17) + "mZ"),
]


def rust_view(recorder, scratch, cols, rows, stream):
    path = os.path.join(scratch, "stock_diff.case")
    with open(path, "w") as handle:
        handle.write(f"term {cols} {rows} 0\nfeed {stream}\nsnap\n")
    out = subprocess.run([recorder, path], capture_output=True, timeout=30).stdout.decode()
    title, replies, lines, cursor = "", "", [], ""
    for line in out.splitlines():
        if line.startswith("ev title "):
            title = line[len("ev title "):].strip('"')
        elif line.startswith("ev reset_title"):
            title = ""
        elif line.startswith("ev write "):
            replies += line[len("ev write "):].strip('"')
        elif line.startswith("cursor "):
            cursor = " ".join(line.split()[1:3])
        elif re.match(r"l -?\d+", line):
            number = int(line.split()[1].rstrip(":"))
            if number >= 0:
                text = line.split(": ", 1)[1] if ": " in line else ""
                text = re.sub(r"\[[^\]]*\]", "", text)
                # Snapshot notation: "+" marks a zero-width character and
                # alacritty keeps the tab character in the cell it starts at.
                text = re.sub(r"\+(\\u[0-9a-f]+;)", r"\1", text).replace("\\u9;", " ")
                lines.append(text.rstrip(" "))
    return cursor, lines, title, replies


def stock_view(stock, cols, rows, stream):
    out = subprocess.run([stock, str(cols), str(rows), stream], capture_output=True, timeout=30)
    cursor, lines, title, replies = "", [], "", ""
    for line in out.stdout.decode(errors="replace").splitlines():
        if line.startswith("cursor "):
            cursor = " ".join(line.split()[1:3])
        elif re.match(r"l \d+:", line):
            lines.append(line.split(": ", 1)[1].rstrip(" ") if ": " in line else "")
        elif line.startswith("title "):
            title = line[len("title "):].strip('"')
        elif line.startswith("replies "):
            replies = line[len("replies "):].strip('"')
    if out.returncode:
        lines.append(f"<exit {out.returncode}>")
    return cursor, lines, title, replies


def main():
    recorder, stock, scratch = sys.argv[1:4]
    differ = 0
    for name, cols, rows, stream in REPROS:
        rust = rust_view(recorder, scratch, cols, rows, stream)
        lib = stock_view(stock, cols, rows, stream)
        same = rust == lib
        differ += not same
        print(f"{'same  ' if same else 'DIFFER'} {name}: {stream}")
        if not same:
            for label, value in zip(("cursor", "screen", "title", "replies"), zip(rust, lib)):
                if value[0] != value[1]:
                    print(f"         {label:8} alacritty {value[0]!r}")
                    print(f"         {'':8} libvterm  {value[1]!r}")
    print(f"{differ}/{len(REPROS)} sequences differ between alacritty and stock libvterm")


if __name__ == "__main__":
    main()
