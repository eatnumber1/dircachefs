# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Unit and end-to-end tests for harness_report."""

import datetime
import io
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

# python3 -I does not put the script's directory on sys.path.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import harness_report  # noqa: E402


def meter_environ(home):
    """An environment whose meters live under `home`: the dashboard directory
    and foreman's runs, where the report looks for the quota readings."""
    environ = {"HOME": home,
               "DCFS_DASHBOARD_DIR": os.path.join(home, "dash"),
               "PATH": os.environ.get("PATH", "/usr/bin:/bin")}
    os.makedirs(environ["DCFS_DASHBOARD_DIR"], exist_ok=True)
    return environ


class HarnessReportTest(unittest.TestCase):
    """Verifies generated harness measurements and report tables."""

    def setUp(self):
        super().setUp()
        self.tmp_dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp_dir.cleanup)
        self.root = self.tmp_dir.name
        # The quota readings live outside the repository: nothing here reads
        # the real home directory.
        self.meters_dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.meters_dir.cleanup)
        self.environ = meter_environ(self.meters_dir.name)

        # Create git repo in self.root with fixture commits.
        subprocess.run(
            ["git", "-C", self.root, "init", "-b", "main"],
            check=True,
            capture_output=True,
        )
        subprocess.run(
            ["git", "-C", self.root, "config", "user.name", "Test User"],
            check=True,
            capture_output=True,
        )
        subprocess.run(
            ["git", "-C", self.root, "config", "user.email", "test@test.com"],
            check=True,
            capture_output=True,
        )

        plan_dir = os.path.join(self.root, "docs", "plan")
        os.makedirs(plan_dir, exist_ok=True)

        fixtures_dir = os.path.join(
            os.path.dirname(os.path.abspath(__file__)),
            "testdata",
            "harness_report",
        )
        shutil.copy(
            os.path.join(fixtures_dir, "dispatch-ledger.tsv"),
            os.path.join(self.environ["DCFS_DASHBOARD_DIR"],
                         "dispatch_ledger.tsv"),
        )
        shutil.copytree(
            os.path.join(fixtures_dir, "review-findings"),
            os.path.join(plan_dir, "review-findings"),
        )

        # Commit for step-1: 100 added lines.
        f1 = os.path.join(self.root, "f1.txt")
        with open(f1, "w", encoding="utf-8") as f:
            f.write("a\n" * 100)
        subprocess.run(
            ["git", "-C", self.root, "add", "f1.txt"],
            check=True,
            capture_output=True,
        )
        subprocess.run(
            [
                "git",
                "-C",
                self.root,
                "commit",
                "-m",
                "step-1: initial implementation",
            ],
            check=True,
            capture_output=True,
        )

        # Commit for step-2: 50 added lines.
        f2 = os.path.join(self.root, "f2.txt")
        with open(f2, "w", encoding="utf-8") as f:
            f.write("b\n" * 50)
        subprocess.run(
            ["git", "-C", self.root, "add", "f2.txt"],
            check=True,
            capture_output=True,
        )
        subprocess.run(
            [
                "git",
                "-C",
                self.root,
                "commit",
                "-m",
                "step-2: add feature",
            ],
            check=True,
            capture_output=True,
        )

        # Commit for step-4: 20 added lines.
        f4 = os.path.join(self.root, "f4.txt")
        with open(f4, "w", encoding="utf-8") as f:
            f.write("c\n" * 20)
        subprocess.run(
            ["git", "-C", self.root, "add", "f4.txt"],
            check=True,
            capture_output=True,
        )
        subprocess.run(
            [
                "git",
                "-C",
                self.root,
                "commit",
                "-m",
                "step-4: draft protocol",
            ],
            check=True,
            capture_output=True,
        )

    def test_end_to_end_report(self):
        script = os.path.join(
            os.path.dirname(os.path.abspath(__file__)),
            "harness_report.py",
        )
        proc = subprocess.run(
            [sys.executable, "-I", script, "--root", self.root],
            env=self.environ,
            capture_output=True,
            text=True,
            check=True,
        )
        out = proc.stdout
        err = proc.stderr

        # Check stderr reports malformed rows.
        self.assertIn("dispatch-ledger.tsv", err)
        self.assertIn("line 6", err)

        # Section 1: Acceptance rate & rounds per step.
        self.assertIn("## 1. Acceptance rate and rounds", out)
        self.assertIn("dcfs-implementer", out)
        self.assertIn("50.0%", out)
        self.assertIn("dcfs-investigator", out)
        self.assertIn("100.0%", out)
        self.assertIn("claude-sonnet-5-5", out)
        self.assertIn("gemini-3.8-flash", out)
        self.assertIn("Brief shape: missing column `brief_shape`", out)
        self.assertIn("Slice size: missing column `slice_size`", out)
        self.assertNotIn("| Brief shape |", out)
        self.assertNotIn("| Slice size |", out)
        # The acceptance rate is over the steps whose rounds are recorded, and
        # the table says how many those are beside the total.
        self.assertIn(
            "| Agent | Steps | With rounds recorded | Accepted at first "
            "review | Acceptance rate | Rounds / step |",
            out,
        )

        # Section 2: Findings by category over time.
        self.assertIn("## 2. Findings by category over time", out)
        self.assertIn("2026-W42", out)
        self.assertIn("2026-W43", out)
        self.assertIn("correctness", out)
        self.assertIn("test-gap", out)

        # Section 3: Tokens per merged line.
        self.assertIn("## 3. Tokens per merged line", out)
        # step-1: 1000 tokens / 100 lines = 10.0
        self.assertIn("step-1", out)
        self.assertIn("10.0", out)
        # step-2: 2500 tokens / 50 lines = 50.0
        self.assertIn("step-2", out)
        self.assertIn("50.0", out)
        # step-3: 5000 tokens / not merged = -
        self.assertIn("step-3", out)
        self.assertIn("not merged", out)
        # step-4: tokens unknown / 20 lines = -
        self.assertIn("step-4", out)
        self.assertIn("unknown", out)

        # Data quality section.
        self.assertIn("## 5. Data quality", out)
        self.assertIn("Malformed rows skipped in dispatch-ledger.tsv: 1", out)
        self.assertIn("Rows with empty rounds in dispatch-ledger.tsv: 1", out)
        self.assertIn("Rows with empty tokens in dispatch-ledger.tsv: 1", out)

    def test_a_malformed_review_file_stops_the_report_naming_the_file(self):
        # A short row is an error naming STEP/NAME.tsv, not a row skipped and
        # counted (F854); main lets it end the run.
        directory = os.path.join(
            self.root, "docs", "plan", "review-findings", "step-9")
        os.makedirs(directory)
        with open(os.path.join(directory, "rev-1.tsv"), "w",
                  encoding="utf-8", newline="") as f:
            f.write("2026-11-16\tstep-9\t1\trev\n")
        with self.assertRaisesRegex(ValueError, "step-9/rev-1.tsv"):
            harness_report.generate_report(
                self.root, stderr=io.StringIO(), environ=self.environ)

    def test_out_flag(self):
        script = os.path.join(
            os.path.dirname(os.path.abspath(__file__)),
            "harness_report.py",
        )
        out_file = os.path.join(self.root, "report.md")
        subprocess.run(
            [
                sys.executable,
                "-I",
                script,
                "--root",
                self.root,
                "--out",
                out_file,
            ],
            env=self.environ,
            capture_output=True,
            text=True,
            check=True,
        )
        self.assertTrue(os.path.exists(out_file))
        with open(out_file, "r", encoding="utf-8") as f:
            content = f.read()
        self.assertIn("## 1. Acceptance rate and rounds", content)
        self.assertIn("## 3. Tokens per merged line", content)

    def test_root_resolution_precedence(self):
        self.assertEqual(
            harness_report.find_repo_root(root_arg="/custom/dir"),
            "/custom/dir",
        )
        self.assertEqual(
            harness_report.find_repo_root(
                root_arg=None,
                environ={"BUILD_WORKSPACE_DIRECTORY": "/from/workspace"},
            ),
            "/from/workspace",
        )
        self.assertEqual(
            harness_report.find_repo_root(
                root_arg=None,
                environ={"DCFS_MAIN_REPO": "/from/main_repo"},
            ),
            "/from/main_repo",
        )


LEDGER_COLUMNS = [
    "id", "dispatched", "step", "task_class", "agent", "model", "effort",
    "tokens", "duration_s", "rounds", "blockers", "shoulds", "nits",
    "escapes", "verdict", "notes", "input_tokens", "output_tokens",
    "cache_read_tokens", "cache_creation_tokens",
]
UTC = datetime.timezone.utc

SONNET = dict(agent="dcfs-implementer", model="claude-sonnet-5-5")
OPUS = dict(agent="dcfs-reviewer", model="claude-opus-5-5")
FLASH = dict(agent="agy", model="gemini-3.8-flash")
ARGON = dict(agent="agy", model="gemini-4-argon")
GO = dict(agent="dcfs-mechanical", model="opencode-go/glm#high")


def ledger_text(*rows):
    lines = ["\t".join(LEDGER_COLUMNS)]
    for row in rows:
        lines.append("\t".join(str(row.get(c, "")) for c in LEDGER_COLUMNS))
    return "\n".join(lines) + "\n"


def agy_panel(pool, remaining, resets):
    """One row of `agy -p /usage`: group, limit, percent remaining, reset."""
    return "%s\tWeekly Limit Remaining\t%d%%\t%s\n" % (pool, remaining, resets)


class GitBoundaryTest(unittest.TestCase):
    """git_all_lines_merged reads the repository at the root it is given and
    no other, wherever the root is (a test root under TMPDIR inside the
    lane read the lane's whole history)."""

    def test_a_root_that_is_not_a_repository_has_no_merged_lines(self):
        # git-init(1), --initial-branch (git 2.28), as the tests above use.
        with tempfile.TemporaryDirectory() as above:
            for args in (["init", "-b", "main"],
                         ["-c", "user.name=T", "-c", "user.email=t@t",
                          "commit", "--allow-empty", "-m", "25.1: landed"]):
                subprocess.run(["git", "-C", above, *args], check=True,
                               capture_output=True)
            root = os.path.join(above, "not a repository")
            os.mkdir(root)
            self.assertEqual(harness_report.git_all_lines_merged(root), {})
            self.assertEqual(
                list(harness_report.git_all_lines_merged(above)), ["25.1"])


class QuotaShareReportTest(unittest.TestCase):
    """The percent of each pool's weekly quota a merged step spent.

    The fixture is built so that every percent is known by hand. The Claude
    week resets 2026-10-30T08:00Z, so the ledger's 2026-10-18 rows fall in the
    week to 2026-10-23T08:00Z; Gemini's resets 2026-10-31T03:07:32Z, Argon's
    03:46:13 and Go's 2026-10-26T00:00Z.
    """

    CLAUDE_RESETS = "2026-10-30T08:00:00Z"
    GEMINI_RESETS = "2026-10-31T03:07:32Z"
    ARGON_RESETS = "2026-10-31T03:46:13Z"
    GO_RESETS = "2026-10-26T00:00:00Z"

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = os.path.join(tmp.name, "repo")
        self.environ = meter_environ(tmp.name)
        self.dash = self.environ["DCFS_DASHBOARD_DIR"]
        self.runs = os.path.join(tmp.name, ".cache", "dcfs", "foreman-runs")
        for d in (os.path.join(self.root, "docs", "plan"), self.runs):
            os.makedirs(d)

    def write(self, path, text, when=None):
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w", encoding="utf-8") as f:
            f.write(text)
        if when:
            stamp = datetime.datetime.fromisoformat(when).timestamp()
            os.utime(path, (stamp, stamp))

    def readings(self):
        """The meters' history: Claude's budget file, Go's pools history, the
        panels foreman saved around two runs and the newest quota.json."""
        self.write(os.path.join(self.dash, "budget.json"), json.dumps([
            {"when": when, "label": "", "target": None, "actual": pct}
            for when, pct in (("2026-10-16T08:00:00Z", 0),
                              ("2026-10-19T00:00:00Z", 25),
                              ("2026-10-22T00:00:00Z", 40),
                              ("2026-10-23T09:00:00Z", 0))]))
        self.write(os.path.join(self.dash, "pools_history.json"), json.dumps([
            {"pool": "OpenCode Go week", "when": "2026-10-21T00:00:00Z",
             "used_pct": 8, "resets": self.GO_RESETS},
            {"pool": "Gemini 4 Argon week", "when": "2026-10-21T00:00:00Z",
             "used_pct": 10, "resets": self.ARGON_RESETS}]))
        self.write(os.path.join(self.dash, "quota.json"), json.dumps([
            {"pool": "Claude week", "used_pct": 7,
             "resets": self.CLAUDE_RESETS},
            {"pool": "Gemini week", "used_pct": 42,
             "resets": self.GEMINI_RESETS},
            {"pool": "Gemini 4 Argon week", "used_pct": 50,
             "resets": self.ARGON_RESETS}]), "2026-10-24T10:00:00+00:00")
        self.write(os.path.join(self.runs, "25.1", "usage.before"),
                   agy_panel("Gemini Models", 90, "2026-10-24T03:07:32Z"),
                   "2026-10-18T12:00:00+00:00")
        self.write(os.path.join(self.runs, "25.1", "usage.after"),
                   agy_panel("Gemini Models", 40, "2026-10-24T03:07:32Z")
                   + agy_panel("Gemini 4 Argon", 90, "2026-10-24T03:46:13Z"),
                   "2026-10-21T12:00:00+00:00")

    def ledger(self):
        self.write(os.path.join(self.dash, "dispatch_ledger.tsv"), ledger_text(
            dict(id="a", step="25.1", dispatched="2026-10-18", tokens=600000,
                 verdict="merged", **SONNET),
            dict(id="b", step="25.2", dispatched="2026-10-18", tokens=300000,
                 verdict="merged", **OPUS),
            dict(id="c", step="25.3", dispatched="2026-10-18", tokens=1100000,
                 verdict="in review", **SONNET),
            dict(id="d", step="survey-1", dispatched="2026-10-18",
                 tokens=3000000, notes="foreman mode=read-only; parent=25.1",
                 **FLASH),
            dict(id="e", step="25.2", dispatched="2026-10-19", tokens=1000000,
                 **FLASH),
            dict(id="f", step="25.2", dispatched="2026-10-05", tokens=500000,
                 **FLASH),
            dict(id="g", step="emb", dispatched="2026-10-19", tokens=500000,
                 notes="foreman mode=read-only; parent=25.1", **ARGON),
            dict(id="h", step="25.2", dispatched="2026-10-20", tokens=2000000,
                 **GO),
            dict(id="i", step="25.1", dispatched="2026-10-12", tokens=1000000,
                 **GO)))

    def report(self):
        script = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                              "harness_report.py")
        proc = subprocess.run(
            [sys.executable, "-I", script, "--root", self.root],
            env=self.environ, capture_output=True, text=True, check=True)
        out = proc.stdout
        self.assertIn("## 4. Quota percent per merged step", out)
        return out[out.index("## 4. Quota percent per merged step"):
                   out.index("## 5. Data quality")]

    def test_each_merged_step_has_its_percent_of_each_pools_week(self):
        self.ledger()
        self.readings()
        section = self.report()
        self.assertIn(
            "| Step | Claude week | Gemini week | "
            "agy Claude/GPT week | ChatGPT Plus week | OpenCode Go week |",
            section)
        # Claude: 2,000,000 tokens moved the meter to 40%, 20% per million.
        # Gemini: 4,500,000 tokens to 60% used (40% remaining). Go:
        # 2,000,000 tokens to 8%, 4% per million.
        self.assertIn("| 25.1 | 12.0 | 46.7 | - | - | unmeasured |",
                      section)
        self.assertIn("| 25.2 | 6.0 | 13.3 (+1 row unmeasured) | - | - | 8.0 |",
                      section)
        self.assertNotIn("| 25.3 |", section)
        self.assertNotIn("Gemini 4 Argon week", section)

    def test_the_weekly_table_is_the_charts_data(self):
        self.ledger()
        self.readings()
        section = self.report()
        self.assertIn(
            "| Pool | Week to | Peak % | Tokens | % per million tokens | "
            "Measured steps | Unmeasured steps | Mean % per measured step |",
            section)
        for row in (
                "| Claude week | 2026-10-23T08:00:00Z | 40 | 2000000 | 20.0 "
                "| 2 | 0 | 9.0 |",
                "| Gemini week | 2026-10-10T03:07:32Z | unmeasured | 500000 "
                "| unmeasured | 0 | 0 | - |",
                "| Gemini week | 2026-10-24T03:07:32Z | 60 | 4500000 | 13.3 "
                "| 1 | 1 | 46.7 |",
                "| OpenCode Go week | 2026-10-19T00:00:00Z | unmeasured "
                "| 1000000 | unmeasured | 0 | 1 | - |",
                "| OpenCode Go week | 2026-10-26T00:00:00Z | 8 | 2000000 "
                "| 4.0 | 1 | 0 | 8.0 |"):
            self.assertIn(row, section)

    def test_without_readings_every_figure_is_unmeasured_not_zero(self):
        self.ledger()
        section = self.report()
        self.assertIn("| 25.1 | unmeasured | unmeasured | - | - "
                      "| unmeasured |", section)
        self.assertNotIn("0.0", section)
        self.assertIn("no reading", section)

    def test_a_small_percent_keeps_its_digits(self):
        self.write(os.path.join(self.dash, "dispatch_ledger.tsv"), ledger_text(
            dict(id="a", step="25.1", dispatched="2026-10-18", tokens=1000000,
                 verdict="merged", **SONNET),
            dict(id="z", step="25.9", dispatched="2026-10-18",
                 tokens=3999000000, verdict="in review", **SONNET)))
        self.readings()
        section = self.report()
        # 4,000,000,000 tokens moved the meter to 40%: 0.01% per million.
        self.assertIn("| 25.1 | 0.01 | - | - | - | - |", section)
        self.assertIn("| Claude week | 2026-10-23T08:00:00Z | 40 | 4000000000 "
                      "| 0.01 | 1 | 0 | 0.01 |", section)

    def test_a_step_that_landed_on_main_counts_though_its_row_does_not_say(
            self):
        self.write(os.path.join(self.dash, "dispatch_ledger.tsv"), ledger_text(
            dict(id="a", step="25.1", dispatched="2026-10-18", tokens=600000,
                 verdict="in review", **SONNET),
            dict(id="b", step="25.2", dispatched="2026-10-18", tokens=300000,
                 verdict="in review", **SONNET),
            dict(id="c", step="25.3", dispatched="2026-10-18", tokens=1100000,
                 verdict="in review", **SONNET)))
        self.readings()
        for args in (["init", "-b", "main"],
                     ["config", "user.name", "Test User"],
                     ["config", "user.email", "test@test.com"],
                     ["commit", "--allow-empty", "-m", "25.1: it landed"]):
            subprocess.run(["git", "-C", self.root, *args], check=True,
                           capture_output=True)
        section = self.report()
        self.assertIn("| 25.1 | 12.0 | - | - | - | - |", section)
        self.assertNotIn("| 25.2 |", section)

    def test_an_unreadable_source_is_said_not_hidden(self):
        self.ledger()
        self.readings()
        self.write(os.path.join(self.runs, "25.1", "tokens.json"), "{")
        section = self.report()
        self.assertIn("meter readings", section)
        self.assertIn("could not be read", section)
        # The pools with other sources still convert.
        self.assertIn("| 25.2 | unmeasured | unmeasured | - | - | 8.0 |",
                      section)

    def test_what_go_cannot_measure_is_said(self):
        self.ledger()
        self.readings()
        section = self.report()
        self.assertIn("OpenCode Go", section)
        self.assertRegex(section, r"(?i)ledger rows? carr(y|ies) no cost")


if __name__ == "__main__":
    unittest.main()
