# SPDX-License-Identifier: MIT
"""Regression for user diff.algorithm changing CI's coverage input (25.39a)."""

import os
import pathlib
import re
import shlex
import subprocess
import sys
import tempfile
import unittest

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

    def test_production_diff_is_myers_despite_user_algorithm(self):
        text = pathlib.Path(WORKFLOW).read_text(encoding="utf-8")
        # Like ci_disk_cache_test.py, inspect the one regular workflow site.
        # YAML has no model of the shell command inside its run scalar; do
        # not execute that scalar (it also runs Bazel and copies coverage).
        commands = re.findall(
            r"^\s*(git [^\n]+)>tools/diff_coverage/input/changes\.diff$",
            text, re.MULTILINE)
        self.assertEqual(len(commands), 1, "expected one production diff")
        command = shlex.split(commands[0])
        self.assertEqual(command.count("$BASE"), 1)
        self.assertEqual(command.count("HEAD"), 1)
        command = ["HEAD^" if arg == "$BASE" else arg for arg in command]

        # All controls retain the producer's flags and revisions. Only the
        # algorithm is varied (git-diff(1), --diff-algorithm).
        control = [arg for arg in command
                   if not arg.startswith("--diff-algorithm=")]
        diff = control.index("diff")
        myers = (control[:diff + 1] + ["--diff-algorithm=myers"] +
                 control[diff + 1:])
        patience = (control[:diff + 1] + ["--diff-algorithm=patience"] +
                    control[diff + 1:])
        canonical = self.git(*myers[1:])
        alternate = self.git(*patience[1:])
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
                self.assertMultiLineEqual(canonical, self.git(*command[1:]))


if __name__ == "__main__":
    prefix = "workflow="
    WORKFLOW = next(a[len(prefix):] for a in sys.argv if a.startswith(prefix))
    sys.argv = [a for a in sys.argv if not a.startswith(prefix)]
    unittest.main()
