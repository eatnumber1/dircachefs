# SPDX-License-Identifier: MIT
"""Unit and end-to-end tests for harness_report."""

import os
import shutil
import subprocess
import sys
import tempfile
import unittest

# python3 -I does not put the script's directory on sys.path.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import harness_report  # noqa: E402


class HarnessReportTest(unittest.TestCase):
    """Verifies generated harness measurements and report tables."""

    def setUp(self):
        super().setUp()
        self.tmp_dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp_dir.cleanup)
        self.root = self.tmp_dir.name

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
            os.path.join(plan_dir, "dispatch-ledger.tsv"),
        )
        shutil.copy(
            os.path.join(fixtures_dir, "review-findings.tsv"),
            os.path.join(plan_dir, "review-findings.tsv"),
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
            capture_output=True,
            text=True,
            check=True,
        )
        out = proc.stdout
        err = proc.stderr

        # Check stderr reports malformed rows.
        self.assertIn("dispatch-ledger.tsv", err)
        self.assertIn("line 6", err)
        self.assertIn("review-findings.tsv", err)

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
        self.assertIn("## 4. Data quality", out)
        self.assertIn("Malformed rows skipped in dispatch-ledger.tsv: 1", out)
        self.assertIn("Malformed rows skipped in review-findings.tsv: 1", out)
        self.assertIn("Rows with empty rounds in dispatch-ledger.tsv: 1", out)
        self.assertIn("Rows with empty tokens in dispatch-ledger.tsv: 1", out)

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


if __name__ == "__main__":
    unittest.main()
