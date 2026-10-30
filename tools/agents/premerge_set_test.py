# SPDX-License-Identifier: MIT
"""The set that `bazel test --config=presubmit //...` runs, over the real graph.

A hand-picked pre-merge set (`//tools/...` and
`//third_party/debian/...`) missed //test/qemu:cov_objects_test, which reads
//tools/agents:BUILD.bazel. The data are the genquery outputs //tools:test_graph
and //tools:test_list that merge_lane reads (TestGraph), given on the command
line as graph=<path> list=<path>; the .bazelrc as bazelrc=<path>.
"""

import sys
import unittest

import merge_lane

BAZELRC = ""  # set from the command line: bazelrc=<//:.bazelrc>
GRAPH = ""  # set from the command line: graph=<//tools:test_graph>
TEST_LIST = ""  # set from the command line: list=<//tools:test_list>

COV_OBJECTS = "//test/qemu:cov_objects_test"
AGENTS_BUILD = "//tools/agents:BUILD.bazel"


class PresubmitSetTest(unittest.TestCase):

    @classmethod
    def setUpClass(cls):
        cls.graph = merge_lane.TestGraph.load(GRAPH, TEST_LIST)
        cls.presubmit = set(cls.graph.presubmit_tests())

    def test_cov_objects_test_is_in_the_set_presubmit_runs(self):
        self.assertIn(COV_OBJECTS, self.presubmit)

    def test_a_change_to_the_agents_build_file_reaches_it(self):
        self.assertIn(COV_OBJECTS, self.graph.tests_reading([AGENTS_BUILD]))

    def test_so_a_change_to_the_agents_build_file_reruns_it_in_presubmit(self):
        rerun = self.presubmit & set(self.graph.tests_reading([AGENTS_BUILD]))
        self.assertIn(COV_OBJECTS, rerun)

    def test_the_sizes_are_the_ones_bazelrc_gives_the_presubmit_config(self):
        # `test:presubmit --test_size_filters=small,medium` in .bazelrc is
        # what Bazel reads; merge_lane.PRESUBMIT_SIZES mirrors it.
        with open(BAZELRC, encoding="utf-8") as f:
            sizes = [line.split("=", 1)[1].strip().split(",")
                     for line in f
                     if line.startswith("test:presubmit --test_size_filters=")]
        self.assertEqual(sizes, [list(merge_lane.PRESUBMIT_SIZES)])

    def test_presubmit_is_the_small_and_medium_tests_that_are_not_manual(self):
        self.assertTrue(self.presubmit <= self.graph.tests)
        sizes = {self.graph.size_of(t) for t in self.presubmit}
        self.assertEqual(sizes, {"small", "medium"})
        left_out = self.graph.tests - self.presubmit
        self.assertTrue(left_out)
        for test in left_out:
            self.assertTrue(
                self.graph.size_of(test) in ("large", "enormous")
                or "manual" in self.graph.tags_of(test), test)


if __name__ == "__main__":
    # bazel passes bazelrc=<path> graph=<path> list=<path>.
    for argument in sys.argv[1:]:
        name, _, value = argument.partition("=")
        if name == "bazelrc":
            BAZELRC = value
        elif name == "graph":
            GRAPH = value
        elif name == "list":
            TEST_LIST = value
    unittest.main(argv=sys.argv[:1])
