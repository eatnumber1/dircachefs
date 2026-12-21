# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Regression for user diff.algorithm changing the coverage check's input
(25.39a), and the pin of CI's one call of the check."""

import os
import pathlib
import re
import subprocess
import sys
import tempfile
import unittest

import diff_coverage_run

WORKFLOW = ""  # set from the command line: workflow=<path>


class CiDiffCoverageTest(unittest.TestCase):

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = pathlib.Path(tmp.name)
        # git(1), ENVIRONMENT: these replace system/global config, without
        # reading or changing the developer's config (tools/gitignore_test.py).
        self.env = {
            "PATH": os.environ["PATH"],
            "HOME": tmp.name,
            "XDG_CONFIG_HOME": tmp.name,
            "GIT_CONFIG_GLOBAL": os.devnull,
            "GIT_CONFIG_SYSTEM": os.devnull,
            # No background maintenance or gc in the scratch repo: it could
            # outlive the test and race its cleanup.
            "GIT_CONFIG_COUNT": "2",
            "GIT_CONFIG_KEY_0": "maintenance.auto",
            "GIT_CONFIG_VALUE_0": "false",
            "GIT_CONFIG_KEY_1": "gc.auto",
            "GIT_CONFIG_VALUE_1": "0",
        }
        self.git("init", "-q")
        source = self.root / "widget.cc"
        # Unique anchors move past a longer repeated block: patience keeps
        # the anchors, Myers keeps the block, changing the added-line count.
        repeated = "  Repeat();\n" * 3
        anchors = "  Alpha();\n  Beta();\n"
        for name, text in (("base", repeated + anchors),
                           ("head", anchors + repeated)):
            source.write_text(text, encoding="utf-8")
            self.git("add", "widget.cc")
            self.git("-c", "user.name=Fixture", "-c", "user.email=a@b",
                     "commit", "-qm", name)

    def git(self, *args):
        return subprocess.run(
            ["git", *args], cwd=self.root, env=self.env, check=True,
            capture_output=True, text=True).stdout

    def test_the_fixture_repo_runs_no_background_git_work(self):
        self.assertEqual(
            "false", self.git("config", "--get", "maintenance.auto").strip())
        self.assertEqual(
            "0", self.git("config", "--get", "gc.auto").strip())

    def test_ci_runs_the_one_command_on_the_published_report(self):
        text = pathlib.Path(WORKFLOW).read_text(encoding="utf-8")
        # Like ci_disk_cache_test.py, inspect the one regular workflow site.
        # YAML has no model of the shell command inside its run scalar; do
        # not execute that scalar (it also runs Bazel).
        commands = re.findall(
            r"^\s*(python3 -I tools/agents/bazel_gate.py bazel run "
            r"//tools/diff_coverage:check -- [^\n]+)$",
            text, re.MULTILINE)
        # Through the gate, like every Bazel client of the workflow
        # (tools/repo_shape.py, bazel_through_the_gate).
        self.assertEqual(commands, [
            'python3 -I tools/agents/bazel_gate.py bazel run '
            '//tools/diff_coverage:check -- --base="$BASE" '
            '--lcov="$PWD/ci-coverage/coverage.lcov"'])
        # The diff is the tool's own: no step of the workflow makes one for
        # it, and nothing is copied into the source tree.
        self.assertNotIn("changes.diff", text)

    def test_production_diff_is_myers_despite_user_algorithm(self):
        # All controls retain the tool's flags and revisions. Only the
        # algorithm is varied (git-diff(1), --diff-algorithm).
        command = list(diff_coverage_run.DIFF_COMMAND)
        self.assertIn("--diff-algorithm=myers", command)
        control = [arg for arg in command
                   if not arg.startswith("--diff-algorithm=")]
        diff = control.index("diff")
        patience = (control[:diff + 1] + ["--diff-algorithm=patience"] +
                    control[diff + 1:])
        canonical = diff_coverage_run.git_diff(
            str(self.root), "HEAD^", "HEAD", self.env)
        alternate = self.git(*patience[1:], "HEAD^", "HEAD")
        self.assertNotEqual(canonical, alternate,
                            "fixture must distinguish Git algorithms")
        self.assertEqual(sum(line.startswith("+") and not line.startswith("+++")
                             for line in canonical.splitlines()), 2)
        self.assertEqual(sum(line.startswith("+") and not line.startswith("+++")
                             for line in alternate.splitlines()), 3)

        self.maxDiff = None
        for algorithm in ("myers", "patience", "histogram"):
            with self.subTest(user_algorithm=algorithm):
                self.git("config", "--local", "diff.algorithm", algorithm)
                self.assertMultiLineEqual(
                    canonical, diff_coverage_run.git_diff(
                        str(self.root), "HEAD^", "HEAD", self.env))


if __name__ == "__main__":
    prefix = "workflow="
    WORKFLOW = next(a[len(prefix):] for a in sys.argv if a.startswith(prefix))
    sys.argv = [a for a in sys.argv if not a.startswith(prefix)]
    unittest.main()
