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
- content: spawn to the host's report that its script saw the app's first
  text (the script polls the screen every 50 ms in both hosts); the exit
  that follows is reported, not compared. With --content-poll MS the
  content comes from runs of their own where both hosts poll every MS ms
  from their start (PAM_DESKTOP_SCRIPT_POLL_MS; the Rust host of those
  runs is --rust-content, the release's sources with that one change);
- idle RSS: the host (and +PHP: the host and its children) during the last
  3 s of 6 s idle after that text, median of the samples of one run;
- CPU: user + system time of the host (and +PHP: with its children) over
  the app's tests/e2e.json (terminal and counter: the text, then 3 s).
  When one host cannot always finish the script on this platform (a step
  fails in one of three warm-up runs, or three times in a row in a round),
  both run the steps before that one, then 1 s, and the app's rounds start
  over; the table says so.

Every cell is the median of the rounds. When C does not have the lower
median in some cell of an application, that application gets --extra more
rounds (all of its cells, interleaved as before) and the medians are taken
again over every round.

A cell fails only when C's median is more than --margin percent above
Rust's (default 11: the largest change of the C-vs-Rust ratio of one cell
between two attempts of the same commit on the hosted runners, 10.86 points
on macOS Intel, rounded up), and abba.py did not settle it. A failing cell
is measured again up to --remeasure times (its kind of run only, --rounds
rounds each, in fresh state), and then counts the median of the medians of
every measurement of it. Exits 1 if a cell still fails.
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


# the kind of run each cell comes from (content: "content" with --content-poll)
KIND_OF = {"first_frame": "startup", "content": "startup", "rss_host": "idle", "rss_total": "idle",
           "cpu_host": "cpu", "cpu_total": "cpu"}
MARGIN = 11.0
REMEASURE = 2


def above_margin(c, r, margin):
    """True when C's median is more than margin percent above Rust's (NaN,
    a cell with no sample, counts as failing)."""
    return not c <= r * (1 + margin / 100)


def failing(c, r, settled, margin):
    """The cells of one application that fail: C more than margin percent
    above Rust, and not settled ("win"/"tie") by abba.py."""
    return [key for key, _, _ in CELLS if above_margin(c[key], r[key], margin) and settled.get(key) not in ("win", "tie")]


def median_of_measurements(measurements):
    """{key: value} from the medians of several measurements of the same
    cells ({key: value} each, NaN where a measurement lacks the cell)."""
    keys = {key for m in measurements for key in m}
    out = {}
    for key in keys:
        values = [m[key] for m in measurements if key in m and m[key] == m[key]]
        out[key] = statistics.median(values) if values else float("nan")
    return out


CPU_STEPS = {}  # app -> number of e2e steps both hosts finish


def steps_before(app_dir, failed):
    """The steps both hosts run when one fails step `failed`: those before
    it, less a click the failed step was to check (where it lands is then
    not the same in both hosts)."""
    with open(os.path.join(app_dir, "tests", "e2e.json")) as f:
        steps = json.load(f)
    kept = failed - 1
    while kept > 0 and isinstance(steps[kept - 1], dict) and ("click" in steps[kept - 1] or "doubleClick" in steps[kept - 1]):
        kept -= 1
    return kept


def script_for(app, app_dir, wait, kind, cpu):
    if kind in ("startup", "content"):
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


def app_dir_of(args, app):
    return os.path.join(args.apps if APPS[app][0] == "apps" else args.examples, app)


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
        if kind == "content":
            env["PAM_DESKTOP_SCRIPT_POLL_MS"] = str(args.content_poll)
            if host == args.rust and args.rust_content:
                host = args.rust_content
        out = subprocess.run(
            [args.probe, str(args.timeout), "--", host, "run", app_dir],
            env=env, stdout=subprocess.PIPE, check=True, text=True,
        ).stdout
        result = json.loads(out)
        with open(env["PROBE_LOG"], errors="replace") as f:
            log = f.read()
        result["passed"] = result["status"] == 0 and "pam-desktop script: passed" in log and result["passed_ms"] >= 0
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


CONTENT_RUNS = False


def record(store, side, app, kind, result):
    cells = store[side][app]
    if kind == "content":
        cells["content"].append(result["passed_ms"])
    elif kind == "startup":
        if result["first_frame_ms"] >= 0:
            cells["first_frame"].append(result["first_frame_ms"])
        if not CONTENT_RUNS:
            cells["content"].append(result["passed_ms"])
        cells["exit"].append(result["exit_ms"])
        cells["cpu_startup"].append(result["cpu_host_s"])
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


def round_of(args, store, app, number, logs, kinds=None):
    hosts = [("c", args.c), ("rust", args.rust)]
    if number % 2:
        hosts.reverse()
    for kind in kinds or KINDS + (("content",) if CONTENT_RUNS else ()):
        for side, host in hosts:
            result = None
            for _ in range(3):
                result = run_once(args, host, app, kind, logs)
                if result["passed"]:
                    break
            if not result["passed"]:
                step = result["failed_step"]
                if kind == "cpu" and APPS[app][2] == "e2e" and step and step - 1 < CPU_STEPS.get(app, 1 << 30):
                    raise Truncate(side, step)
                raise SystemExit(f"{app} {kind} fails on the {side} host:\n" + "\n".join(logs[-3:]))
            record(store, side, app, kind, result)


class Truncate(Exception):
    """A CPU run failed a step of tests/e2e.json three times: the app's
    rounds start over on the steps before it."""

    def __init__(self, side, step):
        super().__init__(side, step)
        self.side, self.step = side, step


def rounds_of(args, store, app, first, count, logs, notes, kinds=None):
    while True:
        try:
            for number in range(first, first + count):
                round_of(args, store, app, number, logs, kinds)
            return
        except Truncate as cut:
            CPU_STEPS[app] = steps_before(app_dir_of(args, app), cut.step)
            note = f"{app}: the {cut.side} host fails step {cut.step} of tests/e2e.json here; CPU over steps 1-{CPU_STEPS[app]} and 1 s for both"
            notes[:] = [n for n in notes if not n.startswith(f"{app}:")] + [note]
            print(note + "; the rounds start over", flush=True)
            for side in store:
                for key in store[side][app]:
                    store[side][app][key].clear()
            count, first = first + count, 0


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
    # abba.py's verdicts: a content or CPU cell C does not win on the
    # medians is settled by the pre-registered paired criterion instead.
    parser.add_argument("--verdicts")
    parser.add_argument("--content-poll", type=int)
    parser.add_argument("--margin", type=float, default=MARGIN,
                        help="percent C may be above Rust in a cell before it fails")
    parser.add_argument("--remeasure", type=int, default=REMEASURE,
                        help="times a failing cell is measured again")
    parser.add_argument("--rust-content")
    args = parser.parse_args()
    global CONTENT_RUNS
    CONTENT_RUNS = bool(args.content_poll)
    if args.rust_content:
        args.rust_content = os.path.abspath(args.rust_content)
    verdicts = {}
    if args.verdicts and os.path.exists(args.verdicts):
        with open(args.verdicts) as f:
            verdicts = json.load(f)
    args.c, args.rust, args.probe = map(os.path.abspath, (args.c, args.rust, args.probe))
    args.apps, args.examples = os.path.abspath(args.apps), os.path.abspath(args.examples)

    logs = []
    extra = ("cpu_host_sys", "wakeups", "cpu_startup", "exit")  # reported, not compared
    store = {side: {app: {key: [] for key in [k for k, _, _ in CELLS] + list(extra)} for app in args.only}
             for side in ("c", "rust")}
    rounds = {}
    notes = []
    measured = {}  # app -> ([C medians per measurement], [Rust medians per measurement])
    remeasured = {}
    for app in args.only:
        for host in (args.c, args.rust):
            run_once(args, host, app, "startup", logs)
            if CONTENT_RUNS:
                run_once(args, host, app, "content", logs)
        if APPS[app][2] == "e2e":
            for side, host in (("C", args.c), ("Rust", args.rust)):
                failures = [run_once(args, host, app, "cpu", logs) for _ in range(3)]
                steps = [r["failed_step"] for r in failures if not r["passed"] and r["failed_step"]]
                if steps and app not in CPU_STEPS:
                    CPU_STEPS[app] = steps_before(app_dir_of(args, app), min(steps))
                    note = f"{app}: the {side} host fails step {min(steps)} of tests/e2e.json here; CPU over steps 1-{CPU_STEPS[app]} and 1 s for both"
                    notes.append(note)
                    print(note, flush=True)
        rounds_of(args, store, app, 0, args.rounds, logs, notes)
        rounds[app] = len(store["c"][app]["content"])
        if losing(store, app) and args.extra:
            print(f"{app}: {', '.join(losing(store, app))} not lower after {rounds[app]} rounds; {args.extra} more", flush=True)
            rounds_of(args, store, app, rounds[app], args.extra, logs, notes)
            rounds[app] = len(store["c"][app]["content"])
        c, r = medians(store, "c", app), medians(store, "rust", app)
        print(app, json.dumps({k: [round(c[k], 3), round(r[k], 3)] for k in c}), flush=True)
        measured[app] = ([c], [r])
        for again in range(args.remeasure):
            c, r = (median_of_measurements(m) for m in measured[app])
            cells = failing(c, r, verdicts.get(app, {}), args.margin)
            if not cells:
                break
            kinds = tuple(dict.fromkeys("content" if CONTENT_RUNS and key == "content" else KIND_OF[key] for key in cells))
            print(f"{app}: {', '.join(cells)} more than {args.margin:g}% above Rust; measured again ({again + 1} of {args.remeasure}: {', '.join(kinds)})", flush=True)
            fresh = {side: {app: {key: [] for key in store[side][app]}} for side in store}
            rounds_of(args, fresh, app, 0, args.rounds, logs, notes, kinds)
            fc, fr = medians(fresh, "c", app), medians(fresh, "rust", app)
            used = {key for key, kind in KIND_OF.items() if kind in kinds or (key == "content" and "content" in kinds)}
            measured[app][0].append({key: fc[key] for key in used})
            measured[app][1].append({key: fr[key] for key in used})
            remeasured[app] = again + 1

    lines = [f"### C host vs Rust 2.3.1: {args.label}", "",
             "| App | Rounds | " + " | ".join(title for _, title, _ in CELLS) + " |",
             "| --- | --- |" + " --- |" * len(CELLS)]
    lost = []
    for app in args.only:
        c, r = (median_of_measurements(m) for m in measured[app])
        row = []
        for key, _, fmt in CELLS:
            a, b = fmt.format(c[key]), fmt.format(r[key])
            settled = verdicts.get(app, {}).get(key)
            if c[key] < r[key]:
                row.append(f"**{a}** / {b}")
            elif settled in ("win", "tie"):
                row.append(f"{a} / {b} (ABBA {settled})")
            elif not above_margin(c[key], r[key], args.margin):
                row.append(f"{a} / **{b}** (+{(c[key] / r[key] - 1) * 100:.1f}%)")
            else:
                row.append(f"{a} / **{b}** (+{(c[key] / r[key] - 1) * 100:.1f}%, fails)")
                lost.append(f"{app} {key}")
        again = f" + {remeasured[app]}x again" if remeasured.get(app) else ""
        lines.append(f"| {app} | {rounds[app]}{again} | " + " | ".join(row) + " |")
    lines += ["", "C / Rust, medians; bold is the lower. (ABBA win/tie): settled by the paired runs of abba.py. "
              f"(+N%): C above Rust within the {args.margin:g}% margin; (fails): beyond it. "
              "\"again\": the failing cells measured again; their value is the median of the measurements' medians."]
    if CONTENT_RUNS:
        lines.append(f"- Content: runs of their own, both hosts polling every {args.content_poll} ms from their start.")
    lines += [f"- {note}" for note in notes]
    lines += ["", "Not compared, C / Rust: exit ms and host CPU s of the startup run; over the CPU runs, host system time s and host wake-ups (macOS) or context switches (Linux):", ""]
    for app in args.only:
        c, r = medians(store, "c", app), medians(store, "rust", app)
        lines.append(f"- {app}: {c['exit']:.0f} / {r['exit']:.0f} ms, {c['cpu_startup']:.3f} / {r['cpu_startup']:.3f} s; {c['cpu_host_sys']:.3f} / {r['cpu_host_sys']:.3f} s, {c['wakeups']:.0f} / {r['wakeups']:.0f}")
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
    if logs:
        print(f"{len(logs)} runs did not pass; the last lines of the first ones:")
        print("\n".join(logs[:6]), flush=True)
    print(text)
    summary = os.environ.get("GITHUB_STEP_SUMMARY")
    if summary:
        with open(summary, "a") as f:
            f.write(text + "\n")
    if args.json:
        with open(args.json, "w") as f:
            json.dump({"label": args.label, "rounds": rounds, "notes": notes, "samples": store, "lost": lost,
                       "margin": args.margin, "measured": measured}, f)
    if lost:
        print(f"C is more than {args.margin:g}% above Rust in: " + ", ".join(lost))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
