# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests for stale_branches.py, on real git repositories in a temp dir."""

import io
import os
import subprocess
import tempfile
import unittest

import stale_branches

GIT_ENV = {
    "GIT_AUTHOR_NAME": "t", "GIT_AUTHOR_EMAIL": "t@example.com",
    "GIT_COMMITTER_NAME": "t", "GIT_COMMITTER_EMAIL": "t@example.com",
    "GIT_CONFIG_GLOBAL": "/dev/null", "GIT_CONFIG_SYSTEM": "/dev/null",
    "PATH": os.environ["PATH"],
}


def git(cwd, *args):
    return subprocess.run(
        ["git", "-C", cwd, *args], env=GIT_ENV, check=True, text=True,
        stdout=subprocess.PIPE, stderr=subprocess.PIPE).stdout.strip()


def commit(cwd, name):
    with open(os.path.join(cwd, name), "w") as f:
        f.write(name)
    git(cwd, "add", name)
    git(cwd, "commit", "-q", "-m", name)


def branches(cwd):
    return set(git(cwd, "for-each-ref", "--format=%(refname:short)",
                   "refs/heads").split())


class StaleBranchesTest(unittest.TestCase):

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.origin = os.path.join(tmp.name, "origin")
        self.lane = os.path.join(tmp.name, "lane-7")
        os.mkdir(self.origin)
        git(self.origin, "init", "-q", "-b", "main")
        commit(self.origin, "base")
        git(tmp.name, "clone", "-q", self.origin, self.lane)
        # merged: tip already in origin/main.
        git(self.lane, "branch", "merged-one")
        # applied: same patch lands on origin under another hash.
        git(self.lane, "checkout", "-q", "-b", "applied-one")
        commit(self.lane, "feature")
        git(self.origin, "checkout", "-q", "-b", "scratch")
        commit(self.origin, "feature")
        git(self.origin, "checkout", "-q", "main")
        git(self.origin, "merge", "-q", "--squash", "scratch")
        git(self.origin, "commit", "-q", "-m", "squashed feature")
        # unmerged: a patch origin does not have.
        git(self.lane, "checkout", "-q", "-b", "unmerged-one", "main")
        commit(self.lane, "wip")
        git(self.lane, "checkout", "-q", "-b", "keep/old", "main")
        git(self.lane, "checkout", "-q", "-b", "current", "main")
        git(self.lane, "fetch", "-q", "origin")

    def run_main(self, *argv):
        out, err = io.StringIO(), io.StringIO()
        code = stale_branches.main(list(argv), stdout=out, stderr=err)
        return code, out.getvalue(), err.getvalue()

    def test_report_classifies_and_changes_nothing(self):
        before = branches(self.lane)
        code, out, err = self.run_main("--lane-dir", self.lane)
        self.assertEqual(code, 0, err)
        lines = out.splitlines()
        self.assertEqual(sorted(lines[:3]), [
            "applied applied-one", "merged merged-one",
            "unmerged unmerged-one"])
        self.assertEqual(lines[3], "merged 1 applied 1 unmerged 1")
        self.assertEqual(len(lines), 4)
        self.assertEqual(branches(self.lane), before)

    def test_apply_keeps_then_deletes_merged_and_applied(self):
        tips = {b: git(self.lane, "rev-parse", b)
                for b in ("merged-one", "applied-one", "unmerged-one")}
        code, out, err = self.run_main("--lane-dir", self.lane, "--apply")
        self.assertEqual(code, 0, err)
        self.assertEqual(branches(self.lane), {
            "main", "current", "unmerged-one", "keep/old",
            "keep/lane-7/merged-one", "keep/lane-7/applied-one"})
        for name in ("merged-one", "applied-one"):
            self.assertEqual(
                git(self.lane, "rev-parse", "keep/lane-7/" + name),
                tips[name])
        self.assertEqual(out.splitlines()[-1],
                         "merged 1 applied 1 unmerged 1 deleted 2")

    def test_apply_leaves_branch_when_keep_ref_differs(self):
        git(self.lane, "branch", "keep/lane-7/merged-one", "applied-one")
        code, out, err = self.run_main("--lane-dir", self.lane, "--apply")
        self.assertEqual(code, 1)
        self.assertIn("merged-one", err)
        self.assertIn("merged-one", branches(self.lane))
        self.assertNotIn("applied-one", branches(self.lane))

    def test_apply_needs_lane_n_directory_name(self):
        odd = self.lane + "x"
        os.rename(self.lane, odd)
        before = branches(odd)
        code, out, err = self.run_main("--lane-dir", odd, "--apply")
        self.assertEqual(code, 1)
        self.assertEqual(err, "stale_branches: --apply needs a directory "
                              "named lane-N, got lane-7x\n")
        self.assertEqual(branches(odd), before)

    def test_dirty_repo_is_refused(self):
        with open(os.path.join(self.lane, "base"), "w") as f:
            f.write("changed")
        code, out, err = self.run_main("--lane-dir", self.lane)
        self.assertEqual(code, 1)
        self.assertEqual(out, "")
        self.assertEqual(err, "stale_branches: %s has uncommitted changes\n"
                         % self.lane)

    def test_missing_dir_is_refused(self):
        code, out, err = self.run_main("--lane-dir", self.lane + "-nope")
        self.assertEqual(code, 1)
        self.assertEqual(err, "stale_branches: %s-nope is not a git "
                              "repository\n" % self.lane)

    def test_missing_base_is_refused(self):
        code, out, err = self.run_main(
            "--lane-dir", self.lane, "--base", "origin/nope")
        self.assertEqual(code, 1)
        self.assertEqual(err, "stale_branches: base origin/nope does not "
                              "exist\n")


if __name__ == "__main__":
    unittest.main()
