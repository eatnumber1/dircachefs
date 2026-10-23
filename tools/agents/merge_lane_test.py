# SPDX-License-Identifier: MIT
"""Tests for merge_lane, run against fake repositories (lane_fixture)."""

import io
import json
import os
import unittest

import lane_fixture
from lane_fixture import commit, git, write
import merge_lane


class MergeLaneTest(lane_fixture.LaneFixture):

    def setUp(self):
        super().setUp()
        git(self.lane, "checkout", "-q", "-b", "step-1")

    def merge(self):
        return merge_lane.merge_lane(self.env, "3", "step-1")

    def test_fast_forwards_main_keeping_the_commit_hashes(self):
        first = commit(self.lane, "1.2: first")
        tip = commit(self.lane, "1.2: second", name="other")

        report = self.merge()

        self.assertEqual(git(self.main, "rev-parse", "HEAD"), tip)
        self.assertEqual(
            git(self.main, "log", "--format=%H", "-2").split(), [tip, first])
        self.assertIn("2 commits", report)

    def test_refuses_a_branch_main_has_moved_past(self):
        commit(self.lane, "1.2: lane work")
        before = commit(self.main, "1.3: main work", name="other")

        with self.assertRaisesRegex(merge_lane.Refusal, "fast-forward"):
            self.merge()

        self.assertEqual(git(self.main, "rev-parse", "HEAD"), before)

    def test_refuses_a_branch_main_already_has(self):
        with self.assertRaisesRegex(merge_lane.Refusal, "nothing to merge"):
            self.merge()

    def test_refuses_a_dirty_main_checkout(self):
        commit(self.lane, "1.2: lane work")
        write(os.path.join(self.main, "tools/repo_shape.py"), "# edited\n")
        before = git(self.main, "rev-parse", "HEAD")

        with self.assertRaisesRegex(merge_lane.Refusal, "uncommitted"):
            self.merge()

        self.assertEqual(git(self.main, "rev-parse", "HEAD"), before)

    def test_refuses_when_main_is_not_on_main(self):
        commit(self.lane, "1.2: lane work")
        git(self.main, "checkout", "-q", "-b", "elsewhere")

        with self.assertRaisesRegex(merge_lane.Refusal, "not on main"):
            self.merge()

    def test_refuses_a_bad_commit_subject_before_merging(self):
        commit(self.lane, "bad subject")
        before = git(self.main, "rev-parse", "HEAD")

        with self.assertRaisesRegex(merge_lane.Refusal, "commit_subjects"):
            self.merge()

        self.assertEqual(git(self.main, "rev-parse", "HEAD"), before)

    def test_rolls_main_back_when_repo_shape_fails(self):
        commit(self.lane, "1.2: break the shape", name="SHAPE_BROKEN")
        before = git(self.main, "rev-parse", "HEAD")

        with self.assertRaisesRegex(merge_lane.Refusal, "repo_shape"):
            self.merge()

        self.assertEqual(git(self.main, "rev-parse", "HEAD"), before)
        shape = os.path.join(self.main, "SHAPE_BROKEN")
        self.assertFalse(os.path.exists(shape))

    def test_clears_the_lane_state_and_keeps_the_others(self):
        commit(self.lane, "1.2: lane work")
        states = os.path.join(self.dashboard, "lane_states.json")
        write(states, json.dumps({
            "lane-3": {"state": "review", "note": "waiting"},
            "lane-4": {"state": "idle", "note": ""},
        }))

        self.merge()

        with open(states, encoding="utf-8") as f:
            self.assertEqual(list(json.load(f)), ["lane-4"])

    def test_leaves_the_lane_state_when_it_refuses(self):
        commit(self.lane, "bad subject")
        states = os.path.join(self.dashboard, "lane_states.json")
        write(states, json.dumps({"lane-3": {"state": "review", "note": ""}}))

        with self.assertRaises(merge_lane.Refusal):
            self.merge()

        with open(states, encoding="utf-8") as f:
            self.assertEqual(list(json.load(f)), ["lane-3"])

    def test_never_pushes(self):
        remote = os.path.join(self.home, "remote.git")
        git(self.home, "init", "-q", "--bare", "-b", "main", remote)
        git(self.main, "remote", "add", "origin", remote)
        git(self.main, "push", "-q", "origin", "main")
        pushed = git(remote, "rev-parse", "main")
        commit(self.lane, "1.2: lane work")

        self.merge()

        self.assertEqual(git(remote, "rev-parse", "main"), pushed)

    def test_refuses_a_lane_that_does_not_exist(self):
        with self.assertRaisesRegex(merge_lane.Refusal, "lane-9"):
            merge_lane.merge_lane(self.env, "9", "step-1")


class MainTest(lane_fixture.LaneFixture):

    def run_main(self, argv):
        out, err = io.StringIO(), io.StringIO()
        status = merge_lane.main(argv, env=self.env, stdout=out, stderr=err)
        return status, out.getvalue(), err.getvalue()

    def test_a_merge_prints_the_report_and_exits_0(self):
        git(self.lane, "checkout", "-q", "-b", "step-1")
        commit(self.lane, "1.2: lane work")

        status, out, err = self.run_main(
            ["--lane", "3", "--branch", "step-1"])

        self.assertEqual((status, err), (0, ""))
        self.assertIn("step-1", out)

    def test_a_refusal_prints_its_reason_on_stderr_and_exits_1(self):
        git(self.lane, "checkout", "-q", "-b", "step-1")

        status, out, err = self.run_main(
            ["--lane", "3", "--branch", "step-1"])

        self.assertEqual((status, out), (1, ""))
        self.assertIn("nothing to merge", err)


if __name__ == "__main__":
    unittest.main()
