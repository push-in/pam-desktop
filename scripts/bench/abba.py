#!/usr/bin/env python3
"""Paired C vs Rust 2.3.1 runs with a criterion fixed before they run
(macOS, where the runner's noise is wider than the differences the
medians of scripts/bench/compare.py can resolve):

    python3 scripts/bench/abba.py --probe build/bench/probe --threads build/bench/threads \\
        --c <C host> --rust <Rust host> --apps <e2e apps> --examples examples \\
        --pairs 40 --json abba.json

The criterion (pre-registered: written here before the runs, the same as
pam-native's for its startup):

- Per application, PAIRS pairs. Pair i runs C then Rust when i is even and
  Rust then C when it is odd (A B, B A, A B, ...), each run a fresh process
  with fresh state, the runs of a pair back to back.
- A pair where a run did not pass is run again, at most PAIRS more times.
- Each run of a pair is the application's startup (its first text, then
  exit) and then its CPU script, both as compare.py defines them, with
  PAM_DESKTOP_PROFILE=1 in both hosts. slack's script stops after step 9 and
  sleeps 1 s: on the macOS runners' small screen Rust 2.3.1 clicks step
  10's "4 replies" where another element covers it (the C driver scrolls
  it into view first), so from there on the hosts would not do the same
  work. (Steps 1-10 until 06/12.)
- Metrics: first frame (ms, startup run, as compare.py), content (ms,
  startup run), main-thread CPU (ms, CPU run, the
  main thread's user + system time, scripts/bench/threads.c), host CPU (s,
  CPU run, every thread of the host) and host + PHP CPU (s, CPU run).
- The engine's time: the core's layout + apply of every commit the host
  reports (PAM_DESKTOP_PROFILE=1 prints them in both hosts); for content,
  of the startup run, for the CPU metrics, of the CPU run.
- Statistic: the median of the pairs' differences C - Rust; its 95%
  interval: percentile bootstrap, 10000 resamples of the pairs, seed 1.
- Verdict per application and metric: "win" when the interval is below 0;
  "tie" when it contains 0; "loss" when it is above 0. Exits 1 on any
  loss. The engine's interval is reported beside it. (Until 06/12 a tie
  also needed the engine's interval below 0, pam-native's rule; counter
  and terminal, whose engine time is the same in both hosts, could then
  only win. The lead set the rule above for both hosts that day, and
  first frame joined the metrics.)

Amendment of 13/12 (push-in/pam-team ADR 0029): "loss" needs the
interval's lower end above MARGIN percent of Rust's median, not just above
0; between 0 and that it is a tie. MARGIN is 2%: the largest lower end a
false loss reached (macOS Intel, run 48448166785 attempt 1, vscode content,
+8.28 ms over 941.99 ms, 0.88%; attempt 2 of the same commit: no loss)
plus one point, or 2%, whichever is larger (fixtures/abba-runs.json, every
run with more than one attempt from 09/12 to 11/12). Significance alone
made a shared runner's 1% drift fail a PR; a C host 2% slower than Rust is
below what a user notices. --margin 0 is the rule before the amendment.
"""
import argparse
import json
import os
import random
import re
import shutil
import statistics
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import compare  # noqa: E402

METRICS = (("first_frame", "first frame ms", "startup"), ("content", "content ms", "startup"), ("cpu_main", "main thread CPU ms", "cpu"),
           ("cpu_host", "host CPU s", "cpu"), ("cpu_total", "host + PHP CPU s", "cpu"))
MARGIN = 2.0  # percent of Rust's median; see the amendment above
COMMIT = re.compile(r"host commit \d+ bytes [0-9.]+ ms: layout ([0-9.]+), apply ([0-9.]+)")


def run(args, host, app, kind):
    where, wait, cpu = compare.APPS[app]
    app_dir = os.path.join(args.apps if where == "apps" else args.examples, app)
    work = tempfile.mkdtemp(prefix="pam-abba-")
    try:
        script = os.path.join(work, "script.json")
        with open(script, "w") as f:
            json.dump(compare.script_for(app, app_dir, wait, kind, cpu), f)
        env = dict(os.environ)
        env.update(
            PAM_DESKTOP_PROFILE="1",
            PAM_DESKTOP_SCRIPT=script,
            PAM_DESKTOP_STATE_DIR=os.path.join(work, "state"),
            PAM_DESKTOP_DATA_DIR=os.path.join(work, "state", "data"),
            PAM_DESKTOP_CACHE_DIR=os.path.join(work, "state", "cache"),
            PAM_DESKTOP_WINDOW="1400x860",
            PROBE_LOG=os.path.join(work, "host.log"),
            PROBE_PID_FILE=os.path.join(work, "pid"),
        )
        probe = subprocess.Popen([args.probe, str(args.timeout), "--", host, "run", app_dir], env=env,
                                 stdout=subprocess.PIPE, text=True)
        threads = None
        for _ in range(2000):
            if os.path.exists(env["PROBE_PID_FILE"]) and os.path.getsize(env["PROBE_PID_FILE"]):
                with open(env["PROBE_PID_FILE"]) as f:
                    threads = subprocess.Popen([args.threads, f.read().strip()], stdout=subprocess.PIPE, text=True)
                break
            time.sleep(0.001)
        out = probe.communicate()[0]
        per_thread = threads.communicate()[0] if threads else ""
        result = json.loads(out)
        with open(env["PROBE_LOG"], errors="replace") as f:
            log = f.read()
        main = sum(float(line.split("\t")[1]) for line in per_thread.splitlines() if line.startswith("main\t"))
        engine = sum(float(a) + float(b) for a, b in COMMIT.findall(log))
        passed = result["status"] == 0 and "pam-desktop script: passed" in log and result["passed_ms"] >= 0
        return {"passed": passed and result["first_frame_ms"] >= 0, "first_frame": result["first_frame_ms"],
                "content": result["passed_ms"], "cpu_main": main, "cpu_host": result["cpu_host_s"],
                "cpu_total": result["cpu_total_s"], "engine": engine}
    finally:
        shutil.rmtree(work, ignore_errors=True)


def interval(diffs, rng):
    stats = []
    n = len(diffs)
    for _ in range(10000):
        stats.append(statistics.median(diffs[rng.randrange(n)] for _ in range(n)))
    stats.sort()
    return statistics.median(diffs), stats[249], stats[9749]


def verdict(low, high, rust_median, margin):
    """The pre-registered verdict of one metric from the 95% interval of the
    pairs' differences C - Rust, with the amendment's margin (percent of
    Rust's median)."""
    if high < 0:
        return "win"
    if low <= rust_median * margin / 100:
        return "tie"
    return "loss"


def main():
    parser = argparse.ArgumentParser()
    for name in ("probe", "threads", "c", "rust", "apps", "examples"):
        parser.add_argument("--" + name, required=True)
    parser.add_argument("--pairs", type=int, default=40)
    parser.add_argument("--timeout", type=int, default=120)
    parser.add_argument("--only", nargs="*", default=list(compare.APPS))
    parser.add_argument("--json")
    parser.add_argument("--margin", type=float, default=MARGIN,
                        help="percent of Rust's median the interval's lower end must pass for a loss")
    args = parser.parse_args()
    for name in ("probe", "threads", "c", "rust", "apps", "examples"):
        setattr(args, name, os.path.abspath(getattr(args, name)))
    compare.CPU_STEPS["slack"] = 9
    rng = random.Random(1)
    verdicts, lines, lost = {}, [], []
    for app in args.only:
        for host in (args.c, args.rust):  # warm-up, not counted
            run(args, host, app, "startup")
        pairs, attempts = [], 0
        while len(pairs) < args.pairs and attempts < 2 * args.pairs:
            attempts += 1
            order = (("c", args.c), ("rust", args.rust)) if len(pairs) % 2 == 0 else (("rust", args.rust), ("c", args.c))
            got = {}
            for side, host in order:
                startup = run(args, host, app, "startup")
                cpu = run(args, host, app, "cpu")
                got[side] = (startup, cpu)
            # A pair with a run that did not pass is run again (at most
            # PAIRS more times in all).
            if all(s["passed"] and c["passed"] for s, c in got.values()):
                pairs.append(got)
        if len(pairs) < 2:
            lost.append(f"{app} (too few pairs passed)")
            continue
        verdicts[app] = {}
        for key, title, kind in METRICS:
            index = 0 if kind == "startup" else 1
            diffs = [p["c"][index][key] - p["rust"][index][key] for p in pairs]
            engine = [p["c"][index]["engine"] - p["rust"][index]["engine"] for p in pairs]
            med, low, high = interval(diffs, rng)
            emed, elow, ehigh = interval(engine, rng)
            c_med = statistics.median(p["c"][index][key] for p in pairs)
            r_med = statistics.median(p["rust"][index][key] for p in pairs)
            result = verdict(low, high, r_med, args.margin)
            if result == "loss":
                lost.append(f"{app} {key}")
            verdicts[app][key] = result
            shown = result
            if result == "tie" and low > 0:
                shown = f"tie (+{low / r_med * 100:.2f}% within {args.margin:g}%)"
            line = (f"| {app} | {title} | {c_med:.3f} / {r_med:.3f} | {med:+.3f} [{low:+.3f}; {high:+.3f}] | "
                    f"{emed:+.2f} [{elow:+.2f}; {ehigh:+.2f}] | {shown} |")
            lines.append(line)
            print(line, flush=True)
    text = "\n".join([f"### C vs Rust 2.3.1, {args.pairs} ABBA pairs (pre-registered, scripts/bench/abba.py)", "",
                      f"Loss: the interval's lower end above {args.margin:g}% of Rust's median.", "",
                      "| App | Metric | C / Rust (median) | C - Rust, median [95% CI] | Engine ms C - Rust [95% CI] | Verdict |",
                      "| --- | --- | --- | --- | --- | --- |"] + lines) + "\n"
    print(text)
    summary = os.environ.get("GITHUB_STEP_SUMMARY")
    if summary:
        with open(summary, "a") as f:
            f.write(text + "\n")
    if args.json:
        with open(args.json, "w") as f:
            json.dump(verdicts, f)
    if lost:
        print("Loss under the pre-registered criterion: " + ", ".join(lost))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
