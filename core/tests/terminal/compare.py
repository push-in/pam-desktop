#!/usr/bin/env python3
"""Runs every case through the Rust recorder and the C driver and compares
their outputs byte for byte. Prints one line per case and, for a failing
case, the first differing line.

    python3 compare.py <recorder> <driver> <case>...
"""
import resource
import subprocess
import sys


def limit():
    # Cap each side at 2 GiB of address space (alacritty can allocate without bound).
    resource.setrlimit(resource.RLIMIT_AS, (2 << 30, 2 << 30))


def run(program, case):
    result = subprocess.run([program, case], capture_output=True, timeout=600, preexec_fn=limit)
    return result.returncode, result.stdout, result.stderr


def main():
    recorder, driver, cases = sys.argv[1], sys.argv[2], sys.argv[3:]
    passed = 0
    for case in cases:
        rcode, rust, rerr = run(recorder, case)
        ccode, c, cerr = run(driver, case)
        if rcode != 0 or ccode != 0:
            print(f"FAIL {case}: exit rust={rcode} c={ccode} {rerr[-300:]!r} {cerr[-300:]!r}")
            continue
        if rust == c:
            passed += 1
            print(f"ok   {case} ({len(rust.splitlines())} lines)")
            continue
        rl, cl = rust.split(b"\n"), c.split(b"\n")
        index = next(i for i in range(max(len(rl), len(cl)))
                     if i >= len(rl) or i >= len(cl) or rl[i] != cl[i])
        op = next((rl[i] for i in range(min(index, len(rl) - 1), -1, -1) if rl[i].startswith(b"> ")), b"")
        print(f"FAIL {case}: line {index + 1} after {op[:120]!r}")
        print(f"     rust: {rl[index][:300] if index < len(rl) else b'<eof>'!r}")
        print(f"     c:    {cl[index][:300] if index < len(cl) else b'<eof>'!r}")
    print(f"{passed}/{len(cases)} cases identical")
    return 0 if passed == len(cases) else 1


if __name__ == "__main__":
    sys.exit(main())
