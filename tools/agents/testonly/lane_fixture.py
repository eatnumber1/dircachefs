# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Fake main checkout and lane clone for the lane script tests.

The layout is the real one under a temporary HOME: the main checkout in
Sources/dircachefs, its lanes in Sources/dircachefs/lanes/lane-N, each a
clone of it. The two checks merge_lane runs are stand-ins here: the real
commit_subjects.sh and repo_shape.py read the real repository.
"""

import os
import subprocess
import tempfile
import unittest

import dashboard_lanes
import pinned_guides

COMMIT_SUBJECTS = """#!/bin/bash
! git log --format=%s "$1" | grep -q '^bad'
"""
REPO_SHAPE = """import os, sys
sys.exit(1 if os.path.exists("SHAPE_BROKEN") else 0)
"""
GIT_IDENTITY = {
    "GIT_AUTHOR_NAME": "t",
    "GIT_AUTHOR_EMAIL": "t@example.com",
    "GIT_COMMITTER_NAME": "t",
    "GIT_COMMITTER_EMAIL": "t@example.com",
}


def git(repo, *args):
    """Runs git in repo; returns stdout, stripped. Fails the test on error."""
    result = subprocess.run(
        ["git", "-C", repo, *args],
        check=True,
        capture_output=True,
        text=True,
        env={**os.environ, **GIT_IDENTITY},
    )
    return result.stdout.strip()


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        f.write(text)


def commit(repo, subject, name="file", text="x\n"):
    """Commits one file change; returns the new commit's hash."""
    write(os.path.join(repo, name), text)
    git(repo, "add", name)
    git(repo, "commit", "-q", "-m", subject)
    return git(repo, "rev-parse", "HEAD")


class LaneFixture(unittest.TestCase):
    """A main checkout and lane-3 under a temporary HOME."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.home = tmp.name
        self.main = os.path.join(self.home, "Sources", "dircachefs")
        self.lane = os.path.join(self.main, "lanes", "lane-3")
        self.dashboard = os.path.join(self.home, "dashboard")
        os.makedirs(self.main)
        git(self.main, "init", "-q", "-b", "main")
        write(os.path.join(self.main, ".github/ci/commit_subjects.sh"),
              COMMIT_SUBJECTS)
        write(os.path.join(self.main, "tools/repo_shape.py"), REPO_SHAPE)
        git(self.main, "add", "-A")
        git(self.main, "commit", "-q", "-m", "1.1: initial")
        git(self.home, "clone", "-q", self.main, self.lane)
        self.env = dashboard_lanes.Env.from_environ({
            "HOME": self.home,
            "DCFS_DASHBOARD_DIR": self.dashboard,
            "DCFS_MAIN_REPO": self.main,
        })
        # The directory of the pinned Google guides that `bazel run` gives
        # merge_lane as data; repo_shape.py here is a stand-in that reads none.
        # The file names are the reader's (pinned_guides.GUIDES).
        self.pinned = os.path.join(self.home, "pinned_guides")
        for name, _, _ in pinned_guides.GUIDES.values():
            write(os.path.join(self.pinned, name), "\n")
        self.env.pinned_guides = self.pinned
