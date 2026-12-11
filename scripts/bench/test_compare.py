"""Tests of the benchmark's verdict (compare.py) and path filter
(needs_bench.py):

    python3 -m unittest discover -s scripts/bench -p 'test_*.py'

The fixture holds the per-application medians of real runs of the job on
the hosted runners (fixtures/hosted-runs.json): two of them failed on noise
alone, the same commit passing on another attempt.
"""
import contextlib
import io
import json
import math
import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import compare  # noqa: E402
from needs_bench import needs_bench  # noqa: E402

with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "fixtures", "hosted-runs.json")) as f:
    RUNS = json.load(f)["runs"]


def split(app_cells):
    """{key: [C, Rust]} -> ({key: C}, {key: Rust})"""
    return ({k: v[0] for k, v in app_cells.items()}, {k: v[1] for k, v in app_cells.items()})


class VerdictTest(unittest.TestCase):
    def test_no_hosted_run_fails_on_noise(self):
        for label, apps in RUNS.items():
            for app, cells in apps.items():
                c, r = split(cells)
                with self.subTest(run=label, app=app):
                    self.assertEqual(compare.failing(c, r, {}, compare.MARGIN), [])

    def test_the_fixture_reproduces_the_old_failures(self):
        """Without a margin, the cells the runs failed on fail again."""
        intel = RUNS["macOS Intel, run 48448166785 attempt 1 (job 148845982483, failed: vscode content)"]
        self.assertIn("content", compare.failing(*split(intel["vscode"]), {}, 0))
        linux = RUNS["Linux arm64, run 48592629000 attempt 5 (job 149481827125, failed: slack cpu_host, cpu_total)"]
        self.assertEqual(compare.failing(*split(linux["slack"]), {}, 0), ["cpu_host", "cpu_total"])

    def test_the_margin_is_the_largest_change_between_attempts(self):
        """11 %: the largest change of a cell's C-vs-Rust ratio between two
        attempts of one commit (macOS Intel, slack content), rounded up."""
        first = RUNS["macOS Intel, run 48448166785 attempt 1 (job 148845982483, failed: vscode content)"]
        second = RUNS["macOS Intel, run 48448166785 attempt 2 (job 148908678271, cancelled after 3 apps)"]
        largest = max(
            abs((first[app][key][0] / first[app][key][1]) - (second[app][key][0] / second[app][key][1])) * 100
            for app in second for key in second[app])
        self.assertAlmostEqual(largest, 10.86, places=2)
        self.assertEqual(compare.MARGIN, math.ceil(largest))

    def test_a_real_regression_still_fails(self):
        for label, apps in RUNS.items():
            for app, cells in apps.items():
                c, r = split(cells)
                c["content"] = r["content"] * 1.30
                with self.subTest(run=label, app=app):
                    self.assertEqual(compare.failing(c, r, {}, compare.MARGIN), ["content"])

    def test_abba_settles_a_cell(self):
        c, r = {key: 120.0 for key in compare.KIND_OF}, {key: 100.0 for key in compare.KIND_OF}
        self.assertEqual(compare.failing(c, r, {"content": "tie", "cpu_host": "win"}, 11),
                         ["first_frame", "rss_host", "rss_total", "cpu_total"])
        self.assertIn("content", compare.failing(c, r, {"content": "loss"}, 11))

    def test_a_missing_cell_fails(self):
        c, r = {key: 1.0 for key in compare.KIND_OF}, {key: 1.0 for key in compare.KIND_OF}
        c["cpu_host"] = float("nan")
        self.assertEqual(compare.failing(c, r, {}, 11), ["cpu_host"])

    def test_margin_boundary(self):
        self.assertFalse(compare.above_margin(111.0, 100.0, 11))
        self.assertTrue(compare.above_margin(111.01, 100.0, 11))
        self.assertFalse(compare.above_margin(99.0, 100.0, 0))
        self.assertTrue(compare.above_margin(100.0, 100.0, 0) is False)

    def test_measured_again_the_median_counts(self):
        """A noisy first measurement (+15 %) and two clean ones pass; a
        regression measured three times stays."""
        first = {"content": 1150.0, "cpu_host": 1.0}
        again = [{"content": 990.0}, {"content": 1010.0}]
        rust = [{"content": 1000.0, "cpu_host": 1.1}, {"content": 1000.0}, {"content": 1000.0}]
        c = compare.median_of_measurements([first] + again)
        r = compare.median_of_measurements(rust)
        self.assertEqual(c, {"content": 1010.0, "cpu_host": 1.0})
        self.assertFalse(compare.above_margin(c["content"], r["content"], 11))
        slow = compare.median_of_measurements([{"content": 1300.0}, {"content": 1290.0}, {"content": 1310.0}])
        self.assertTrue(compare.above_margin(slow["content"], r["content"], 11))

    def test_nan_samples_are_left_out_of_the_median(self):
        values = compare.median_of_measurements([{"content": float("nan")}, {"content": 5.0}])
        self.assertEqual(values, {"content": 5.0})
        self.assertTrue(math.isnan(compare.median_of_measurements([{"content": float("nan")}])["content"]))


class MainTest(unittest.TestCase):
    """compare.main() end to end, with run_once replaced by a stand-in that
    reports C's content as slow during the first `noisy` startup runs."""

    def run_main(self, c_content, noisy, extra=()):
        calls = []
        startups = {"c": 0}

        def fake_run_once(args, host, app, kind, logs):
            side = "c" if host == args.c else "rust"
            calls.append((side, kind))
            content = 500.0
            if side == "c" and kind == "startup":
                startups["c"] += 1
                content = c_content if startups["c"] <= noisy else 495.0
            base = 0.95 if side == "c" else 1.0
            return {"status": 0, "passed": True, "failed_step": None, "first_frame_ms": 400.0 * base,
                    "passed_ms": content, "exit_ms": 6000.0, "cpu_host_s": 0.3 * base, "cpu_total_s": 0.5 * base,
                    "cpu_host_sys_s": 0.05, "wakeups": 10,
                    "rss": [[t, 40e6 * base, 70e6 * base] for t in range(0, 6001, 200)]}

        saved = (compare.run_once, sys.argv, compare.CONTENT_RUNS)
        compare.run_once = fake_run_once
        sys.argv = ["compare.py", "--probe", "p", "--c", "c-host", "--rust", "rust-host", "--apps", "a",
                    "--examples", "e", "--only", "counter", "--rounds", "3", "--extra", "2", *extra]
        out = io.StringIO()
        try:
            with contextlib.redirect_stdout(out):
                status = compare.main()
        finally:
            compare.run_once, sys.argv, compare.CONTENT_RUNS = saved
        return status, out.getvalue(), calls

    def test_noise_measured_away(self):
        # 1 warm-up + 5 rounds of slow content (+20 %), then clean
        status, out, calls = self.run_main(600.0, noisy=6)
        self.assertEqual(status, 0, out)
        self.assertIn("content more than 11% above Rust; measured again (1 of 2: startup)", out)
        self.assertIn("| counter | 5 + 1x again |", out)
        # measuring again: 3 rounds of the startup kind only, both hosts
        self.assertEqual(sorted(calls[-6:]), [("c", "startup")] * 3 + [("rust", "startup")] * 3)

    def test_within_the_margin_needs_no_new_measurement(self):
        status, out, _ = self.run_main(540.0, noisy=10**6)  # +8 %
        self.assertEqual(status, 0, out)
        self.assertNotIn("measured again (", out)
        self.assertIn("(+8.0%)", out)

    def test_a_regression_fails_after_two_more_measurements(self):
        status, out, calls = self.run_main(650.0, noisy=10**6)  # +30 %
        self.assertEqual(status, 1)
        self.assertIn("measured again (2 of 2: startup)", out)
        self.assertIn("C is more than 11% above Rust in: counter content", out)
        self.assertIn("(+30.0%, fails)", out)

    def test_margin_zero_is_the_old_rule(self):
        status, out, _ = self.run_main(540.0, noisy=10**6, extra=("--margin", "0", "--remeasure", "0"))
        self.assertEqual(status, 1, out)


class NeedsBenchTest(unittest.TestCase):
    def test_measured_paths(self):
        for path in (
            "core/src/layout.c", "engine/src/flex.c", "pixels/src/png.c", "include/pam_desktop.h", "Makefile",
            "backends/gtk/src/window.c", "backends/appkit/src/window.m", "host/src/host.c",
            # the terminal row is an SSH shell: pam-desktop#54 is measured
            "host/modules/ssh/src/ssh_session.c", "host/modules/ssh/vendor/mbedtls/library/ctr_drbg.c",
            "host/adapters/ssh/ssh_core_driver.c", "packages/ssh/src/SshSession.php",
            "packages/desktop/src/App.php", "packages/desktop/bin/pam-desktop", "packages/desktop-ui/src/Button.php",
            "composer.json", "examples/vscode/index.php", "examples/slack/tests/e2e.json", "examples/terminal/index.php",
            "scripts/bench/compare.py", "scripts/e2e-setup.sh", "scripts/package-host.sh",
            ".github/workflows/platforms.yml",
            "something/new.c",
        ):
            with self.subTest(path=path):
                self.assertTrue(needs_bench(path))

    def test_paths_that_cannot_move_a_measurement(self):
        for path in (
            "README.md", "CHANGELOG.md", "docs/ssh.md", "host/modules/ssh/README.md", "packages/ssh/README.md",
            "LICENSE", "LICENSE-APACHE", "NOTICE",
            "core/tests/layout_test.c", "host/modules/ssh/tests/test_ssh.c", "packages/desktop/tests/AppTest.php",
            "backends/gtk/tests/run.sh", "packages/ssh/phpunit.xml.dist",
            "backends/win32/src/window.c", "host/windows/pam-desktop.rc",
            "examples/chat/index.php", "examples/showcase/index.php",
            ".github/workflows/ci.yml", ".github/workflows/release.yml", "scripts/check-glibc.sh",
        ):
            with self.subTest(path=path):
                self.assertFalse(needs_bench(path))

    def test_the_cli(self):
        import subprocess
        script = os.path.join(os.path.dirname(os.path.abspath(__file__)), "needs_bench.py")
        docs = subprocess.run([sys.executable, script], input="docs/ssh.md\nCHANGELOG.md\n", capture_output=True, text=True)
        self.assertEqual(docs.stdout, "false\n")
        code = subprocess.run([sys.executable, script], input="docs/ssh.md\ncore/src/a.c\n", capture_output=True, text=True)
        self.assertEqual(code.stdout, "true\n")
        self.assertIn("core/src/a.c", code.stderr)
        empty = subprocess.run([sys.executable, script], input="", capture_output=True, text=True)
        self.assertEqual(empty.stdout, "false\n")

    def test_the_workflow_diff_lists_both_sides_of_a_rename(self):
        """platforms.yml's own `git diff`, run on a repository where a measured
        file moved to docs/: without --no-renames it lists docs/ only."""
        import re
        import shutil
        import subprocess
        import tempfile
        root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
        with open(os.path.join(root, ".github", "workflows", "platforms.yml")) as f:
            commands = re.findall(r'git diff [^)\n]*"\$\{BASE\}\.\.\.HEAD"', f.read())
        self.assertEqual(len(commands), 1, commands)
        if shutil.which("git") is None:
            self.skipTest("git is not installed")
        with tempfile.TemporaryDirectory() as repo:
            def git(*args):
                return subprocess.run(
                    ["git", "-c", "user.name=t", "-c", "user.email=t@example.invalid", *args],
                    cwd=repo, check=True, capture_output=True, text=True,
                ).stdout
            git("init", "-q")
            os.makedirs(os.path.join(repo, "host", "src"))
            os.makedirs(os.path.join(repo, "docs"))
            with open(os.path.join(repo, "host", "src", "host.c"), "w") as f:
                f.write("int main(void) { return 0; }\n" * 20)
            git("add", "-A")
            git("commit", "-qm", "base")
            base = git("rev-parse", "HEAD").strip()
            git("mv", "host/src/host.c", "docs/host.c")
            git("commit", "-qm", "move")
            paths = subprocess.run(
                ["bash", "-c", commands[0]], cwd=repo, env={**os.environ, "BASE": base},
                check=True, capture_output=True, text=True,
            ).stdout.split()
        self.assertIn("host/src/host.c", paths)
        self.assertTrue(any(needs_bench(path) for path in paths))


if __name__ == "__main__":
    unittest.main()
