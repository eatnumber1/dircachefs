# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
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
        GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_SYSTEM=os.devnull,
        # No background maintenance or gc in the repo: it could outlive the
        # test and race its cleanup.
        GIT_CONFIG_COUNT="2", GIT_CONFIG_KEY_0="maintenance.auto",
        GIT_CONFIG_VALUE_0="false", GIT_CONFIG_KEY_1="gc.auto",
        GIT_CONFIG_VALUE_1="0")
    return subprocess.run(
        ["git", "-C", repo] + list(args), env=env, capture_output=True,
        text=True, check=False)


class GitignoreTest(unittest.TestCase):

    def test_the_fixture_repo_runs_no_background_git_work(self):
        for key, value in (("maintenance.auto", "false"), ("gc.auto", "0")):
            done = git(self.repo, self.home, "config", "--get", key)
            self.assertEqual(value, done.stdout.strip())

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


def _arg(prefix):
    """Returns the value of the command-line argument `prefix`<value> and
    removes it from sys.argv, so unittest does not see it."""
    value = next(a for a in sys.argv if a.startswith(prefix))[len(prefix):]
    sys.argv = [a for a in sys.argv if not a.startswith(prefix)]
    return value


if __name__ == "__main__":
    GITIGNORE = _arg("gitignore=")
    unittest.main()
