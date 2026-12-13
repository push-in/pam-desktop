"""Tests of abba.py's verdict and its margin (ADR 0029 in push-in/pam-team):

    python3 -m unittest discover -s scripts/bench -p 'test_*.py'

The fixture holds the tables abba.py printed in every run of the job with
more than one attempt (fixtures/abba-runs.json): one of them reported a
loss that another attempt of the same commit did not.
"""
import contextlib
import io
import json
import math
import os
import random
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import abba  # noqa: E402

with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "fixtures", "abba-runs.json")) as f:
    RUNS = json.load(f)["runs"]

FALSE_LOSS = "macOS Intel, run 48448166785 attempt 1 (job 148845982483, commit c1d0449a)"
SAME_COMMIT = "macOS Intel, run 48448166785 attempt 2 (job 148908678271, commit c1d0449a)"


def cells():
    for label, apps in RUNS.items():
        for app, metrics in apps.items():
            for key, (c_med, r_med, med, low, high, printed) in metrics.items():
                yield label, app, key, r_med, low, high, printed


class VerdictTest(unittest.TestCase):
    def test_without_a_margin_the_fixture_reproduces_the_printed_verdicts(self):
        for label, app, key, r_med, low, high, printed in cells():
            with self.subTest(run=label, app=app, metric=key):
                self.assertEqual(abba.verdict(low, high, r_med, 0), printed)

    def test_the_old_failure_was_noise(self):
        """The loss of attempt 1 is gone in attempt 2 of the same commit."""
        self.assertEqual(RUNS[FALSE_LOSS]["vscode"]["content"][5], "loss")
        self.assertEqual(RUNS[SAME_COMMIT]["vscode"]["content"][5], "tie")
        losses = [(label, app, key) for label, app, key, *_, printed in cells() if printed == "loss"]
        self.assertEqual(losses, [(FALSE_LOSS, "vscode", "content")])

    def test_the_margin_is_the_largest_false_lower_end_plus_one_point(self):
        largest = max(low / r_med * 100 for _, _, _, r_med, low, _, printed in cells() if printed == "loss")
        self.assertAlmostEqual(largest, 0.879, places=3)
        self.assertEqual(abba.MARGIN, max(2.0, largest + 1))

    def test_no_run_of_the_fixture_fails_with_the_margin(self):
        for label, app, key, r_med, low, high, _ in cells():
            with self.subTest(run=label, app=app, metric=key):
                self.assertNotEqual(abba.verdict(low, high, r_med, abba.MARGIN), "loss")

    def test_c_five_percent_slower_still_fails(self):
        """The noisy cell with C 5% of Rust's median slower."""
        c_med, r_med, med, low, high, _ = RUNS[FALSE_LOSS]["vscode"]["content"]
        shift = r_med * 0.05
        self.assertEqual(abba.verdict(low + shift, high + shift, r_med, abba.MARGIN), "loss")

    def test_c_five_percent_slower_fails_through_the_interval(self):
        """40 pairs, the run-to-run noise of a hosted runner (sd 3% of a
        950 ms content), C 5% slower: the bootstrap interval loses; the same
        noise with C 1% slower ties."""
        noise = random.Random(7)
        for slower, expected in ((1.05, "loss"), (1.01, "tie")):
            rust = [950 + noise.gauss(0, 28.5) for _ in range(40)]
            c = [r * slower + noise.gauss(0, 28.5) for r in rust]
            med, low, high = abba.interval([a - b for a, b in zip(c, rust)], random.Random(1))
            with self.subTest(slower=slower):
                self.assertEqual(abba.verdict(low, high, 950, abba.MARGIN), expected)

    def test_margin_boundary(self):
        self.assertEqual(abba.verdict(-5.0, -0.1, 100.0, 2), "win")
        self.assertEqual(abba.verdict(-1.0, 3.0, 100.0, 2), "tie")
        self.assertEqual(abba.verdict(2.0, 9.0, 100.0, 2), "tie")
        self.assertEqual(abba.verdict(2.01, 9.0, 100.0, 2), "loss")
        self.assertEqual(abba.verdict(0.01, 9.0, 100.0, 0), "loss")
        self.assertEqual(abba.verdict(0.0, 9.0, 100.0, 0), "tie")


class MainTest(unittest.TestCase):
    """abba.main() end to end, with run replaced by a stand-in whose C host
    is `slower` times Rust's content (950 ms) on a runner whose speed drifts
    by up to 5% between pairs (what the pairing cancels) with 3 ms of noise
    per run; every other metric is the same in both hosts."""

    def run_main(self, slower, extra=()):
        noise = random.Random(3)
        calls = [0]

        def fake_run(args, host, app, kind):
            calls[0] += 1
            drift = 1 + 0.05 * math.sin(calls[0] / 16)
            content = 950 * drift * (slower if host == args.c else 1) + noise.gauss(0, 3)
            return {"passed": True, "first_frame": 400.0, "content": content, "cpu_main": 100.0,
                    "cpu_host": 0.3, "cpu_total": 0.5, "engine": 10.0}

        saved = (abba.run, sys.argv)
        abba.run = fake_run
        sys.argv = ["abba.py", "--probe", "p", "--threads", "t", "--c", "c-host", "--rust", "rust-host",
                    "--apps", "a", "--examples", "e", "--only", "vscode", "--pairs", "40", *extra]
        out = io.StringIO()
        try:
            with contextlib.redirect_stdout(out):
                status = abba.main()
        finally:
            abba.run, sys.argv = saved
        return status, out.getvalue()

    def test_within_the_margin_is_a_tie(self):
        status, out = self.run_main(1.01)
        self.assertEqual(status, 0, out)
        self.assertIn("Loss: the interval's lower end above 2% of Rust's median.", out)
        self.assertRegex(out, r"\| vscode \| content ms \| .* \| tie \(\+[01]\.\d\d% within 2%\) \|")

    def test_the_old_rule_with_margin_zero(self):
        status, out = self.run_main(1.01, ("--margin", "0"))
        self.assertEqual(status, 1, out)
        self.assertIn("Loss under the pre-registered criterion: vscode content", out)

    def test_five_percent_slower_fails(self):
        status, out = self.run_main(1.05)
        self.assertEqual(status, 1, out)
        self.assertRegex(out, r"\| vscode \| content ms \| .* \| loss \|")


if __name__ == "__main__":
    unittest.main()
