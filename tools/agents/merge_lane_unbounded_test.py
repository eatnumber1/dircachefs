# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""A test of merge_lane, run against fake repositories (lane_fixture)."""

import unittest
from unittest import mock

import lane_fixture
from lane_fixture import commit, git
import merge_lane


class NoBoundOnCodeMergesTest(lane_fixture.LaneFixture):
    """There is no bound on the code merges since a large-tier pass (russ,
    2026-10-30: the large-tier merge bound is deleted)."""

    def setUp(self):
        super().setUp()
        # The merges need no pre-merge record and no review verdict
        # (PremergeTest and ReviewGateTest in merge_lane_test.py are the
        # tests of those gates).
        for gate in ("check_premerge", "check_review"):
            patch = mock.patch.object(merge_lane, gate)
            patch.start()
            self.addCleanup(patch.stop)

    def stage(self, name):
        git(self.lane, "fetch", "-q", self.main, "main")
        git(self.lane, "checkout", "-q", "-B", "step-" + name, "FETCH_HEAD")
        commit(self.lane, "1.2: work", name=name)
        return "step-" + name

    def test_a_code_merge_after_more_than_sixteen_is_not_refused(self):
        for k in range(17):
            merge_lane.merge_lane(self.env, "3", self.stage("code%d" % k))
        branch = self.stage("code17")

        try:
            merge_lane.merge_lane(self.env, "3", branch)
        except merge_lane.Refusal as refusal:
            self.fail("refused after 17 code merges: %s" % refusal)

        self.assertEqual(git(self.main, "log", "--format=%s", "-1"),
                         "1.2: work")


if __name__ == "__main__":
    unittest.main()
