# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The set that `bazel test --config=presubmit //...` runs, over the real graph.

A hand-picked pre-merge set (`//tools/...` and
`//third_party/debian/...`) missed //test/qemu:cov_objects_test, which reads
//tools/agents:BUILD.bazel. The data are the genquery outputs //tools:test_graph
and //tools:test_list that test_graph reads (TestGraph), given on the command
line as graph=<path> list=<path>; the .bazelrc as bazelrc=<path>.
"""

import os
import subprocess
import sys
import tempfile
import unittest

import bazel_gate
import test_graph

BAZELRC = ""  # set from the command line: bazelrc=<//:.bazelrc>
GRAPH = ""  # set from the command line: graph=<//tools:test_graph>
TEST_LIST = ""  # set from the command line: list=<//tools:test_list>

COV_OBJECTS = "//test/qemu:cov_objects_test"


class PresubmitSetTest(unittest.TestCase):

    @classmethod
    def setUpClass(cls):
        cls.graph = test_graph.TestGraph.load(GRAPH, TEST_LIST)
        cls.presubmit = set(cls.graph.presubmit_tests())

    def test_cov_objects_test_is_in_the_set_presubmit_runs(self):
        self.assertIn(COV_OBJECTS, self.presubmit)

    def test_the_sizes_are_the_ones_bazelrc_gives_the_presubmit_config(self):
        # `test:presubmit --test_size_filters=small,medium` in .bazelrc is
        # what Bazel reads; test_graph.PRESUBMIT_SIZES mirrors it.
        with open(BAZELRC, encoding="utf-8") as f:
            sizes = [line.split("=", 1)[1].strip().split(",")
                     for line in f
                     if line.startswith("test:presubmit --test_size_filters=")]
        self.assertEqual(sizes, [list(test_graph.PRESUBMIT_SIZES)])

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


class AffectedTestsTest(unittest.TestCase):
    """The tests the coverage step runs for a change of C++ are the graph's
    own `tests_reading`, in the presubmit tier: here the one C++ file of
    tools/agents, the fake program's launcher."""

    FILES = ["tools/agents/testonly/py_fake.cc"]

    def test_it_is_tests_reading_in_the_tier_over_the_real_graph(self):
        graph = test_graph.TestGraph.load(GRAPH, TEST_LIST)
        with tempfile.TemporaryDirectory() as tmp:
            repo = os.path.join(tmp, "repo")
            for build in ("tools/BUILD.bazel", "tools/agents/BUILD.bazel"):
                path = os.path.join(repo, build)
                os.makedirs(os.path.dirname(path), exist_ok=True)
                open(path, "w").close()
            identity = {"GIT_AUTHOR_NAME": "t", "GIT_AUTHOR_EMAIL": "t@x",
                        "GIT_COMMITTER_NAME": "t", "GIT_COMMITTER_EMAIL": "t@x"}
            for args in (["init", "-q"], ["add", "-A"],
                         ["commit", "-q", "-m", "1.1: x"]):
                subprocess.run(["git", "-C", repo] + args, check=True,
                               env={**os.environ, **identity})
            bin_dir = os.path.join(tmp, "bin")
            os.makedirs(os.path.join(bin_dir, "tools"))
            os.symlink(os.path.abspath(GRAPH),
                       os.path.join(bin_dir, "tools", "test_graph"))
            os.symlink(os.path.abspath(TEST_LIST),
                       os.path.join(bin_dir, "tools", "test_list"))

            def bazel(args, capture):
                return 0, bin_dir + "\n"

            got = bazel_gate.affected_tests(bazel, repo, self.FILES)

        labels = ["//tools/agents:" + f[len("tools/agents/"):]
                  for f in self.FILES]
        expected = [t for t in graph.tests_reading(labels)
                    if t in set(graph.presubmit_tests())]
        self.assertEqual(got, expected)
        self.assertIn("//tools/agents:python_script_test", got)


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
