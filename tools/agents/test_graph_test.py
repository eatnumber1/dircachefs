# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests for test_graph: which tests read which labels."""

import unittest

import test_graph


# The test graph of Bazel's query (`--output=xml --noimplicit_deps`) for a
# repository of two libraries, each with a test, and a docs test that reads a
# doc; the list of the tests.
GRAPH = """<?xml version="1.1" encoding="UTF-8" standalone="no"?>
<query version="2">
    <source-file name="//tools:BUILD.bazel"/>
    <source-file name="//tools:a.cc"/>
    <source-file name="//tools:b.cc"/>
    <source-file name="//docs:plan.md"/>
    <rule class="cc_library" location="/r/tools/BUILD.bazel:1:11" name="//tools:a_lib">
        <list name="srcs">
            <label value="//tools:a.cc"/>
        </list>
        <rule-input name="//tools:a.cc"/>
        <rule-input name="//tools:BUILD.bazel"/>
    </rule>
    <rule class="cc_test" location="/r/tools/BUILD.bazel:5:8" name="//tools:a_test">
        <rule-input name="//tools:a_lib"/>
    </rule>
    <rule class="cc_test" location="/r/tools/BUILD.bazel:9:8" name="//tools:b_test">
        <list name="srcs">
            <label value="//tools:b.cc"/>
        </list>
        <rule-input name="//tools:b.cc"/>
    </rule>
    <rule class="py_test" location="/r/docs/BUILD.bazel:1:8" name="//docs:plan_test">
        <rule-input name="//docs:plan.md"/>
    </rule>
</query>
"""
TESTS = "//tools:a_test\n//tools:b_test\n//docs:plan_test\n"


# A test reads a genrule's output file, not the genrule, and the genrule reads
# its program through `tools` (F234): the XML links the test to the file and
# the genrule to the program, and the file to the genrule by the genrule's
# <rule-output>.
GENRULE_GRAPH = """<?xml version="1.0" encoding="UTF-8" standalone="no"?>
<query version="2">
    <source-file name="//tools:gen.py"/>
    <rule class="py_binary" location="/r/tools/BUILD.bazel:1:10" name="//tools:gen_bin">
        <rule-input name="//tools:gen.py"/>
    </rule>
    <rule class="genrule" location="/r/tools/BUILD.bazel:5:8" name="//tools:gen">
        <list name="tools">
            <label value="//tools:gen_bin"/>
        </list>
        <rule-input name="//tools:gen_bin"/>
        <rule-output name="//tools:out.txt"/>
    </rule>
    <rule class="sh_test" location="/r/tools/BUILD.bazel:9:8" name="//tools:gen_test">
        <rule-input name="//tools:out.txt"/>
    </rule>
</query>
"""


class TestGraphTest(unittest.TestCase):

    def graph(self):
        return test_graph.TestGraph.parse(GRAPH, TESTS)

    def test_a_test_reads_a_source_through_the_library_it_links(self):
        self.assertEqual(
            self.graph().tests_reading(["//tools:a.cc"]), ["//tools:a_test"])

    def test_the_tests_of_several_files_are_sorted_and_not_repeated(self):
        self.assertEqual(
            self.graph().tests_reading(
                ["//tools:b.cc", "//tools:a.cc", "//tools:a.cc"]),
            ["//tools:a_test", "//tools:b_test"])

    def test_only_tests_are_returned(self):
        self.assertNotIn(
            "//tools:a_lib", self.graph().tests_reading(["//tools:a.cc"]))

    def test_a_changed_build_file_reaches_every_rule_of_its_package(self):
        # b_test does not list its BUILD file as an input.
        self.assertEqual(
            self.graph().tests_reading(["//tools:BUILD.bazel"]),
            ["//tools:a_test", "//tools:b_test"])

    def test_a_test_reads_the_program_of_the_genrule_that_makes_its_input(self):
        graph = test_graph.TestGraph.parse(
            GENRULE_GRAPH, "//tools:gen_test\n")
        self.assertEqual(graph.tests_reading(["//tools:gen.py"]),
                         ["//tools:gen_test"])

    def test_a_file_no_rule_reads_affects_no_test(self):
        self.assertEqual(self.graph().tests_reading(["//tools:new.cc"]), [])

    def test_text_that_is_not_the_graph_is_refused(self):
        with self.assertRaisesRegex(test_graph.Refusal, "test graph"):
            test_graph.TestGraph.parse("not xml", TESTS)

    def test_a_listed_test_the_graph_lacks_is_refused(self):
        with self.assertRaisesRegex(test_graph.Refusal, "//tools:c_test"):
            test_graph.TestGraph.parse(GRAPH, TESTS + "//tools:c_test\n")



if __name__ == "__main__":
    unittest.main()
