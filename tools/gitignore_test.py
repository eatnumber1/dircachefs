# SPDX-License-Identifier: MIT
"""Test of the checked-in .gitignore's entry for a lane's private .review/
directory (rule worker-readable-scratch).

Foreman gives every worker TMPDIR=LANE/.review/tmp, so a fresh clone must
ignore .review/ from the checked-in file alone. The lanes' own
.git/info/exclude and a user's global excludes also match it, so the test
runs `git check-ignore` in a new repository with those sources emptied, and
the control run shows that the repository ignores nothing without the file.
"""

import os
import shutil
import subprocess
import sys
import tempfile
import unittest

GITIGNORE = ""  # set from the command line: gitignore=<path>
GITATTRIBUTES = ""  # gitattributes=<path>
FOLLOWUPS = ""  # followups=<path>

REVIEW_FILE = ".review/tmp/scratch.txt"


def git(repo, home, *args):
    """Runs git in `repo` with no system or global config, and returns the
    completed process.

    git(1), https://git-scm.com/docs/git: if GIT_CONFIG_GLOBAL is set,
    neither $HOME/.gitconfig nor $XDG_CONFIG_HOME/git/config is read, if
    GIT_CONFIG_SYSTEM is set the system config is not read, and either "can
    be set to /dev/null to skip reading configuration files of the
    respective level" (git-config(1) lists both in its ENVIRONMENT section,
    https://git-scm.com/docs/git-config).
    """
    env = dict(
        os.environ, HOME=home, XDG_CONFIG_HOME=home,
        GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_SYSTEM=os.devnull)
    return subprocess.run(
        ["git", "-C", repo] + list(args), env=env, capture_output=True,
        text=True, check=False)


class GitignoreTest(unittest.TestCase):

    def setUp(self):
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp)
        self.home = os.path.join(tmp, "home")
        self.repo = os.path.join(tmp, "repo")
        os.makedirs(self.home)
        subprocess.run(
            ["git", "init", "-q", self.repo], check=True, capture_output=True)
        # A fresh repository's exclude file is only comments; empty it so no
        # per-clone line can pass the test.
        with open(os.path.join(self.repo, ".git", "info", "exclude"), "w"):
            pass
        os.makedirs(os.path.join(self.repo, ".review", "tmp"))
        with open(os.path.join(self.repo, REVIEW_FILE), "w") as f:
            f.write("scratch\n")

    # `git check-ignore -q` prints nothing and sets the exit status: 0 when
    # a path is ignored, 1 when none is, 128 on a fatal error (EXIT STATUS
    # and OPTIONS in https://git-scm.com/docs/git-check-ignore).
    def test_nothing_ignores_review_without_the_checked_in_file(self):
        result = git(self.repo, self.home, "check-ignore", "-q", REVIEW_FILE)
        self.assertEqual(1, result.returncode, result.stderr)

    def test_checked_in_gitignore_ignores_review(self):
        shutil.copy(GITIGNORE, os.path.join(self.repo, ".gitignore"))
        result = git(self.repo, self.home, "check-ignore", "-q", REVIEW_FILE)
        self.assertEqual(0, result.returncode, result.stderr)
        status = git(
            self.repo, self.home, "status", "--porcelain",
            "--untracked-files=all")
        self.assertNotIn(".review", status.stdout)


FOLLOWUPS_PATH = "docs/plan/followups.tsv"


class GitattributesTest(unittest.TestCase):
    """The checked-in .gitattributes makes two branches that each append a
    row to docs/plan/followups.tsv merge without a conflict.

    gitattributes(5), "Built-in merge drivers"
    (https://git-scm.com/docs/gitattributes): `union` runs a 3-way file
    level merge for text files but takes the lines from both versions
    instead of leaving conflict markers. So two appended rows both land.
    Only conflicting hunks change: where one side's edit or deletion and
    the other side's change fall in the same hunk, both versions survive
    as duplicates; a non-overlapping edit or deletion merges cleanly.
    """

    def setUp(self):
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp)
        self.home = os.path.join(tmp, "home")
        self.repo = os.path.join(tmp, "repo")
        os.makedirs(self.home)
        subprocess.run(
            ["git", "init", "-q", "-b", "main", self.repo], check=True,
            capture_output=True)
        os.makedirs(os.path.join(self.repo, "docs", "plan"))

    def commit_all(self, message):
        git(self.repo, self.home, "add", "-A")
        result = git(
            self.repo, self.home, "-c", "user.name=t", "-c",
            "user.email=t@example.com", "commit", "-q", "-m", message)
        self.assertEqual(0, result.returncode, result.stderr)

    def append_on_branch(self, branch, row):
        result = git(self.repo, self.home, "checkout", "-q", "-b", branch,
                     "main")
        self.assertEqual(0, result.returncode, result.stderr)
        with open(os.path.join(self.repo, FOLLOWUPS_PATH), "a") as f:
            f.write(row)
        self.commit_all("append " + branch)

    def two_appending_branches(self, attributes):
        """Commits the real followups.tsv (and, if `attributes` is not
        None, that .gitattributes text) on main, then a and b that each
        append a row; leaves b checked out."""
        shutil.copy(FOLLOWUPS, os.path.join(self.repo, FOLLOWUPS_PATH))
        if attributes is not None:
            with open(os.path.join(self.repo, ".gitattributes"), "w") as f:
                f.write(attributes)
        self.commit_all("base")
        self.append_on_branch("a", "F9001\t2026-10-28\tx\tt\trow a\topen\n")
        git(self.repo, self.home, "checkout", "-q", "main")
        self.append_on_branch("b", "F9002\t2026-10-28\tx\tt\trow b\topen\n")

    def read_followups(self):
        with open(os.path.join(self.repo, FOLLOWUPS_PATH)) as f:
            return f.read()

    def test_merge_without_the_attribute_conflicts(self):
        self.two_appending_branches(None)
        result = git(
            self.repo, self.home, "-c", "user.name=t", "-c",
            "user.email=t@example.com", "merge", "--no-edit", "a")
        self.assertNotEqual(0, result.returncode, result.stdout)

    def test_checked_in_gitattributes_merges_two_appended_rows(self):
        with open(GITATTRIBUTES) as f:
            attributes = f.read()
        self.two_appending_branches(attributes)
        result = git(
            self.repo, self.home, "-c", "user.name=t", "-c",
            "user.email=t@example.com", "merge", "--no-edit", "a")
        self.assertEqual(0, result.returncode, result.stdout + result.stderr)
        text = self.read_followups()
        self.assertIn("row a", text)
        self.assertIn("row b", text)
        self.assertNotIn("<<<<<<<", text)

    def test_gitattributes_has_only_the_followups_line(self):
        with open(GITATTRIBUTES) as f:
            lines = [line.strip() for line in f
                     if line.strip() and not line.startswith("#")]
        self.assertEqual([FOLLOWUPS_PATH + " merge=union"], lines)


def _arg(prefix):
    """Returns the value of the command-line argument `prefix`<value> and
    removes it from sys.argv, so unittest does not see it."""
    value = next(a for a in sys.argv if a.startswith(prefix))[len(prefix):]
    sys.argv = [a for a in sys.argv if not a.startswith(prefix)]
    return value


if __name__ == "__main__":
    GITIGNORE = _arg("gitignore=")
    GITATTRIBUTES = _arg("gitattributes=")
    FOLLOWUPS = _arg("followups=")
    unittest.main()
