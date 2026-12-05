#!/usr/bin/env python3
"""The C host against a Rust release host on the six real applications.

    python3 scripts/bench/compare.py --probe build/bench/probe \
        --c build/pam-desktop --rust rust/bin/pam-desktop \
        --apps "$PAM_E2E_DIR" --examples examples --rounds 9 --extra 12 \
        --c-archive dist/c.tar.gz --rust-archive rust.tar.gz --label "macOS arm64"

Both hosts run the same applications with the same PHP, each run in fresh
state, data and cache directories, C and Rust alternating (which one goes
first flips every round), after one warm-up run of each. Per application:

- first frame: spawn to the first on-screen window wider than 200 px;
- content: spawn to exit of a script that waits for the app's first text;
- idle RSS: the host (and +PHP: the host and its children) during the last
  3 s of 6 s idle after that text, median of the samples of one run;
- CPU: user + system time of the host (and +PHP: with its children) over
  the app's tests/e2e.json (terminal and counter: the text, then 3 s).
  When one host cannot finish the script on this platform (a step fails in
  the warm-up run), both run its steps before that one, then 1 s; the
  table says so.

Every cell is the median of the rounds. When C does not have the lower
median in some cell of an application, that application gets --extra more
rounds (all of its cells, interleaved as before) and the medians are taken
again over every round. Exits 1 unless C is lower in every cell.
"""
import argparse
import json
import os
import re
import shutil
import statistics
import subprocess
import sys
import tempfile

APPS = {
    "slack": ("apps", "Acme Inc", "e2e"),
    "spotify": ("apps", "Daily Mix 1", "e2e"),
    "trello": ("apps", "Product Launch", "e2e"),
    "vscode": ("apps", "EXPLORER", "e2e"),
    # The status bar reads "Connected" only until the shell reports its size.
    "terminal": ("examples", "×", 3000),
    "counter": ("examples", "Count: 0", 3000),
}
KINDS = ("startup", "idle", "cpu")
CELLS = (
    ("first_frame", "First frame ms", "{:.0f}"),
    ("content", "Content ms", "{:.0f}"),
    ("rss_host", "Idle RSS MB", "{:.1f}"),
    ("rss_total", "Idle RSS +PHP MB", "{:.1f}"),
    ("cpu_host", "CPU host s", "{:.3f}"),
    ("cpu_total", "CPU +PHP s", "{:.3f}"),
)


CPU_STEPS = {}  # app -> number of e2e steps both hosts finish


def script_for(app, app_dir, wait, kind, cpu):
    if kind == "startup":
        return [{"wait": wait}]
    if kind == "idle":
        return [{"wait": wait}, {"sleep": 6000}]
    if cpu == "e2e":
        with open(os.path.join(app_dir, "tests", "e2e.json")) as f:
            steps = json.load(f)
        if app in CPU_STEPS:
            steps = steps[:CPU_STEPS[app]] + [{"sleep": 1000}]
        return steps
    return [{"wait": wait}, {"sleep": cpu}]


def run_once(args, host, app, kind, logs):
    where, wait, cpu = APPS[app]
    app_dir = os.path.join(args.apps if where == "apps" else args.examples, app)
    work = tempfile.mkdtemp(prefix="pam-bench-")
    try:
        script = os.path.join(work, "script.json")
        with open(script, "w") as f:
            json.dump(script_for(app, app_dir, wait, kind, cpu), f)
        env = dict(os.environ)
        env.update(
            PAM_DESKTOP_SCRIPT=script,
            PAM_DESKTOP_STATE_DIR=os.path.join(work, "state"),
            PAM_DESKTOP_DATA_DIR=os.path.join(work, "state", "data"),
            PAM_DESKTOP_CACHE_DIR=os.path.join(work, "state", "cache"),
            PAM_DESKTOP_WINDOW="1400x860",
            GDK_DEBUG="no-portals",
            GTK_USE_PORTAL="0",
            PROBE_LOG=os.path.join(work, "host.log"),
        )
        out = subprocess.run(
            [args.probe, str(args.timeout), "--", host, "run", app_dir],
            env=env, stdout=subprocess.PIPE, check=True, text=True,
        ).stdout
        result = json.loads(out)
        with open(env["PROBE_LOG"], errors="replace") as f:
            log = f.read()
        result["passed"] = result["status"] == 0 and "pam-desktop script: passed" in log
        failed = re.search(r"pam-desktop script: FAILED at step (\d+)", log)
        result["failed_step"] = int(failed.group(1)) if failed else None
        if not result["passed"]:
            logs.append(f"--- {app} {kind} {host} (exit {result['status']})\n" + "\n".join(log.splitlines()[-25:]))
        return result
    finally:
        shutil.rmtree(work, ignore_errors=True)


def idle_rss(result):
    end = result["exit_ms"]
    window = [s for s in result["rss"] if end - 3600 <= s[0] <= end - 600] or result["rss"][-30:]
    return (statistics.median(s[1] for s in window) / 1e6, statistics.median(s[2] for s in window) / 1e6)


def record(store, side, app, kind, result):
    cells = store[side][app]
    if kind == "startup":
        if result["first_frame_ms"] >= 0:
            cells["first_frame"].append(result["first_frame_ms"])
        cells["content"].append(result["exit_ms"])
    elif kind == "idle":
        host, total = idle_rss(result)
        cells["rss_host"].append(host)
        cells["rss_total"].append(total)
    else:
        cells["cpu_host"].append(result["cpu_host_s"])
        cells["cpu_total"].append(result["cpu_total_s"])
        cells["cpu_host_sys"].append(result["cpu_host_sys_s"])
        cells["wakeups"].append(result["wakeups"])


def medians(store, side, app):
    return {key: statistics.median(v) if v else float("nan") for key, v in store[side][app].items()}


def losing(store, app):
    c, r = medians(store, "c", app), medians(store, "rust", app)
    return [key for key, _, _ in CELLS if not c[key] < r[key]]


def round_of(args, store, app, number, logs):
    hosts = [("c", args.c), ("rust", args.rust)]
    if number % 2:
        hosts.reverse()
    for kind in KINDS:
        for side, host in hosts:
            result = None
            for _ in range(3):
                result = run_once(args, host, app, kind, logs)
                if result["passed"]:
                    break
            if not result["passed"]:
                raise SystemExit(f"{app} {kind} fails on the {side} host:\n" + "\n".join(logs[-3:]))
            record(store, side, app, kind, result)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--probe", required=True)
    parser.add_argument("--c", required=True)
    parser.add_argument("--rust", required=True)
    parser.add_argument("--apps", required=True, help="the e2e copies of slack, spotify, trello and vscode")
    parser.add_argument("--examples", required=True)
    parser.add_argument("--rounds", type=int, default=9)
    parser.add_argument("--extra", type=int, default=12)
    parser.add_argument("--timeout", type=int, default=120)
    parser.add_argument("--only", nargs="*", default=list(APPS))
    parser.add_argument("--c-archive")
    parser.add_argument("--rust-archive")
    parser.add_argument("--c-binary")
    parser.add_argument("--rust-binary")
    parser.add_argument("--label", default=sys.platform)
    parser.add_argument("--json")
    args = parser.parse_args()
    args.c, args.rust, args.probe = map(os.path.abspath, (args.c, args.rust, args.probe))
    args.apps, args.examples = os.path.abspath(args.apps), os.path.abspath(args.examples)

    logs = []
    extra = ("cpu_host_sys", "wakeups")  # reported, not compared
    store = {side: {app: {key: [] for key in [k for k, _, _ in CELLS] + list(extra)} for app in args.only}
             for side in ("c", "rust")}
    rounds = {}
    notes = []
    for app in args.only:
        for host in (args.c, args.rust):
            run_once(args, host, app, "startup", logs)
        if APPS[app][2] == "e2e":
            for side, host in (("C", args.c), ("Rust", args.rust)):
                failures = [run_once(args, host, app, "cpu", logs) for _ in range(2)]
                steps = [r["failed_step"] for r in failures if not r["passed"] and r["failed_step"]]
                if len(steps) == 2 and app not in CPU_STEPS:
                    CPU_STEPS[app] = min(steps) - 1
                    note = f"{app}: the {side} host fails step {min(steps)} of tests/e2e.json here; CPU over steps 1-{CPU_STEPS[app]} and 1 s for both"
                    notes.append(note)
                    print(note, flush=True)
        for number in range(args.rounds):
            round_of(args, store, app, number, logs)
        rounds[app] = args.rounds
        if losing(store, app) and args.extra:
            print(f"{app}: {', '.join(losing(store, app))} not lower after {args.rounds} rounds; {args.extra} more", flush=True)
            for number in range(args.rounds, args.rounds + args.extra):
                round_of(args, store, app, number, logs)
            rounds[app] += args.extra
        c, r = medians(store, "c", app), medians(store, "rust", app)
        print(app, json.dumps({k: [round(c[k], 3), round(r[k], 3)] for k in c}), flush=True)

    lines = [f"### C host vs Rust 2.3.1: {args.label}", "",
             "| App | Rounds | " + " | ".join(title for _, title, _ in CELLS) + " |",
             "| --- | --- |" + " --- |" * len(CELLS)]
    lost = []
    for app in args.only:
        c, r = medians(store, "c", app), medians(store, "rust", app)
        row = []
        for key, _, fmt in CELLS:
            a, b = fmt.format(c[key]), fmt.format(r[key])
            if c[key] < r[key]:
                row.append(f"**{a}** / {b}")
            else:
                row.append(f"{a} / **{b}**")
                lost.append(f"{app} {key}")
        lines.append(f"| {app} | {rounds[app]} | " + " | ".join(row) + " |")
    lines += ["", "C / Rust, medians; bold is the lower."] + [f"- {note}" for note in notes]
    lines += ["", "Over the CPU runs (not compared): host system time s, host wake-ups (macOS) or context switches (Linux), C / Rust:", ""]
    for app in args.only:
        c, r = medians(store, "c", app), medians(store, "rust", app)
        lines.append(f"- {app}: {c['cpu_host_sys']:.3f} / {r['cpu_host_sys']:.3f} s, {c['wakeups']:.0f} / {r['wakeups']:.0f}")
    sizes = []
    for what, c_path, r_path in (("binary", args.c_binary, args.rust_binary), ("archive (.tar.gz)", args.c_archive, args.rust_archive)):
        if c_path and r_path:
            a, b = os.path.getsize(c_path), os.path.getsize(r_path)
            sizes.append(f"| {what} | {'**' if a < b else ''}{a / 1e6:.2f} MB{'**' if a < b else ''} | {'**' if b <= a else ''}{b / 1e6:.2f} MB{'**' if b <= a else ''} |")
            if not a < b:
                lost.append(f"size {what}")
    if sizes:
        lines += ["", "| Size | C | Rust 2.3.1 |", "| --- | --- | --- |"] + sizes
    text = "\n".join(lines) + "\n"
    print(text)
    summary = os.environ.get("GITHUB_STEP_SUMMARY")
    if summary:
        with open(summary, "a") as f:
            f.write(text + "\n")
    if args.json:
        with open(args.json, "w") as f:
            json.dump({"label": args.label, "rounds": rounds, "notes": notes, "samples": store, "lost": lost}, f)
    if lost:
        print("C is not lower in: " + ", ".join(lost))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
