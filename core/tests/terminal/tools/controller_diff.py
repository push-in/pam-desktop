#!/usr/bin/env python3
"""Runs .ctl scripts (and seeded ones) through the Rust controller and the C
port and compares their outputs byte for byte.

    python3 controller_diff.py RUST_BIN C_BIN [--seeds A:B] [--ops N] [--keep DIR] [script.ctl ...]
"""
import argparse
import os
import pathlib
import re
import resource
import subprocess
import sys
import tempfile

HERE = pathlib.Path(__file__).resolve().parent


def limit():
    # alacritty's shrink_columns loop allocates until memory runs out: cap it.
    resource.setrlimit(resource.RLIMIT_AS, (2 << 30, 2 << 30))


def run(binary, script, timeout):
    try:
        result = subprocess.run([binary, script], capture_output=True, timeout=timeout, preexec_fn=limit)
    except subprocess.TimeoutExpired:
        return None, b"", b"timeout"
    return result.returncode, result.stdout, result.stderr


DEVIATIONS = 0


def compare(rust, c, script, label, keep):
    """True when identical; a Rust panic or hang (the alacritty deviations of
    docs/terminal.md) with a clean C run counts apart, as in fuzz_diff.py."""
    global DEVIATIONS
    k = run(c, script, 120)
    r = run(rust, script, 20)
    oom = b"memory allocation of" in r[2]  # the shrink_columns loop under the cap
    if r[0] != 0 and k[0] == 0 and (r[0] is None or oom or b"panicked" in r[2]):
        DEVIATIONS += 1
        where = re.search(rb"panicked at ([^:]+:\d+)", r[2])
        what = "hangs" if r[0] is None else "loops until out of memory" if oom else "panics"
        print(f"deviation {label}: alacritty {what}" + (f" ({where.group(1).decode()})" if where else ""))
        return True
    if r[0] == k[0] == 0 and r[1] == k[1]:
        return True
    rl = r[1].decode("utf-8", "replace").splitlines()
    kl = k[1].decode("utf-8", "replace").splitlines()
    line = next((i for i, (a, b) in enumerate(zip(rl, kl)) if a != b), min(len(rl), len(kl)))
    print(f"DIFF {label}: exit {r[0]}/{k[0]}, first difference at output line {line + 1}")
    for name, lines in (("rust", rl), ("c", kl)):
        for text in lines[max(0, line - 3):line + 2]:
            print(f"  {name}| {text[:200]}")
    if r[2] or k[2]:
        print("  stderr:", (r[2] + k[2]).decode("utf-8", "replace")[:600])
    if keep:
        os.makedirs(keep, exist_ok=True)
        target = pathlib.Path(keep) / (label.replace("/", "_") + ".ctl")
        target.write_bytes(pathlib.Path(script).read_bytes())
    return False


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("rust")
    parser.add_argument("c")
    parser.add_argument("--seeds", default="")
    parser.add_argument("--ops", type=int, default=120)
    parser.add_argument("--keep", default="")
    parser.add_argument("scripts", nargs="*")
    args = parser.parse_intermixed_args()
    total = failed = 0
    for script in args.scripts:
        total += 1
        failed += not compare(args.rust, args.c, script, os.path.basename(script), args.keep)
    if args.seeds:
        start, end = (int(x) for x in args.seeds.split(":"))
        with tempfile.TemporaryDirectory() as tmp:
            for seed in range(start, end):
                path = os.path.join(tmp, f"seed{seed}.ctl")
                text = subprocess.run([sys.executable, str(HERE / "gen_controller.py"), str(seed), str(args.ops)],
                                      capture_output=True, check=True).stdout
                pathlib.Path(path).write_bytes(text)
                total += 1
                failed += not compare(args.rust, args.c, path, f"seed{seed}", args.keep)
    print(f"{total - failed - DEVIATIONS}/{total} identical, {DEVIATIONS} alacritty deviations, {failed} differ")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
