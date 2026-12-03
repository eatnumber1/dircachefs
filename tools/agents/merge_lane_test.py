# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests for merge_lane, run against fake repositories (lane_fixture)."""

import contextlib
import io
import json
import os
import shutil
import sys
import unittest
from unittest import mock

import lane_fixture
from lane_fixture import commit, git, write
import merge_lane
import premerge
import review_verdict


# The file the evidence check appends its events to, and the rule its refusals
# name (premerge.TRACE_ENV; docs/rules/process/fail-no-answer.md).
EVIDENCE_TRACE_ENV = "DCFS_EVIDENCE_TRACE"
FAIL_NO_ANSWER = "docs/rules/process/fail-no-answer.md"
# The version of the diff-coverage part of the record that this reads
# (COVERAGE_VERSION), and the C++ it covers (premerge.is_code).
COVERAGE_VERSION = 1
CODE_PREFIXES = ("dcfs/", "bench/", "tools/")


def trace_for(test_id):
    """The tracer of a test when the run records traces for the model
    (DCFS_MERGE_TRACE_DIR, formal/MergeTrace.tla); else None."""
    directory = os.environ.get("DCFS_MERGE_TRACE_DIR")
    if not directory:
        return None
    return merge_lane.file_tracer(os.path.join(directory, test_id + ".jsonl"))


class MergeFixture(lane_fixture.LaneFixture):
    """A lane whose merges need no pre-merge record and no review verdict, so
    that the tests of the other gates need not write them (PremergeTest and
    ReviewGateTest are the ones that do), and that runs from any source
    (GateSourceTest is the one that checks it)."""

    def setUp(self):
        super().setUp()
        for gate in ("check_premerge", "check_review", "check_gate_source"):
            patch = mock.patch.object(merge_lane, gate)
            patch.start()
            self.addCleanup(patch.stop)


class MergeLaneTest(MergeFixture):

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


class PinnedGuidesTest(MergeFixture):
    """The pinned Google guides reach repo_shape.py by one explicit option,
    `--pinned-guides=DIR`; main has no bazel-* symlink to find them by, and
    a missing path is no answer, which refuses
    (docs/rules/process/fail-no-answer.md)."""

    def setUp(self):
        super().setUp()
        git(self.lane, "checkout", "-q", "-b", "step-1")
        self.argv = os.path.join(self.home, "repo_shape_argv")
        script = os.path.join(self.home, "record_repo_shape.py")
        write(script, "import sys\n"
              "with open(%r, 'w') as f:\n"
              "    f.write('\\n'.join(sys.argv[1:]))\n" % self.argv)
        patch = mock.patch.object(merge_lane, "REPO_SHAPE", script)
        patch.start()
        self.addCleanup(patch.stop)

    def given(self):
        with open(self.argv, encoding="utf-8") as f:
            return f.read().split("\n")

    def test_a_merge_hands_repo_shape_the_guides_directory(self):
        commit(self.lane, "1.2: lane work")

        merge_lane.merge_lane(self.env, "3", "step-1")

        self.assertIn("--pinned-guides=" + self.pinned, self.given())

    def test_a_check_hands_repo_shape_the_guides_directory(self):
        commit(self.lane, "1.2: lane work")

        self.assertEqual([], merge_lane.check_lane(self.env, "3", "step-1"))

        self.assertIn("--pinned-guides=" + self.pinned, self.given())

    def test_a_missing_path_refuses_a_merge_and_names_it(self):
        commit(self.lane, "1.2: lane work")
        before = git(self.main, "rev-parse", "HEAD")
        self.env.pinned_guides = os.path.join(self.home, "no_such_dir")

        with self.assertRaisesRegex(merge_lane.Refusal, "no_such_dir"):
            merge_lane.merge_lane(self.env, "3", "step-1")

        self.assertEqual(git(self.main, "rev-parse", "HEAD"), before)

    def test_a_missing_path_is_a_reason_of_a_check(self):
        commit(self.lane, "1.2: lane work")
        self.env.pinned_guides = os.path.join(self.home, "no_such_dir")

        reasons = merge_lane.check_lane(self.env, "3", "step-1")

        self.assertEqual(1, len(reasons), reasons)
        self.assertIn("no_such_dir", reasons[0])
        self.assertIn(FAIL_NO_ANSWER, reasons[0])
        # No answer is its own status: land must never blame the tree.
        self.assertEqual(merge_lane.NO_ANSWER_STATUS, reasons.status())

    def test_a_directory_without_a_guide_refuses_and_names_the_guide(self):
        commit(self.lane, "1.2: lane work")
        os.remove(os.path.join(self.pinned, "pyguide.md"))

        with self.assertRaisesRegex(merge_lane.Refusal, "pyguide.md"):
            merge_lane.merge_lane(self.env, "3", "step-1")

    def test_no_path_given_refuses(self):
        commit(self.lane, "1.2: lane work")
        self.env.pinned_guides = ""

        with self.assertRaisesRegex(merge_lane.Refusal, "pinned"):
            merge_lane.merge_lane(self.env, "3", "step-1")

    def test_the_pinned_file_option_gives_the_directory_of_the_file(self):
        commit(self.lane, "1.2: lane work")
        self.env.pinned_guides = ""
        out, err = io.StringIO(), io.StringIO()
        try:
            status = merge_lane.main(
                ["--check", "--lane", "3", "--branch", "step-1",
                 "--pinned-file", os.path.join(self.pinned, "cppguide.html")],
                env=self.env, stdout=out, stderr=err)
        except SystemExit as exit:  # argparse's usage error
            status = exit.code

        self.assertEqual((0, ""), (status, err.getvalue()), out.getvalue())
        self.assertIn("--pinned-guides=" + self.pinned, self.given())


class TestGraphTest(unittest.TestCase):

    def graph(self):
        return merge_lane.TestGraph.parse(GRAPH, TESTS)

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
        graph = merge_lane.TestGraph.parse(
            GENRULE_GRAPH, "//tools:gen_test\n")
        self.assertEqual(graph.tests_reading(["//tools:gen.py"]),
                         ["//tools:gen_test"])

    def test_a_file_no_rule_reads_affects_no_test(self):
        self.assertEqual(self.graph().tests_reading(["//tools:new.cc"]), [])

    def test_text_that_is_not_the_graph_is_refused(self):
        with self.assertRaisesRegex(merge_lane.Refusal, "test graph"):
            merge_lane.TestGraph.parse("not xml", TESTS)

    def test_a_listed_test_the_graph_lacks_is_refused(self):
        with self.assertRaisesRegex(merge_lane.Refusal, "//tools:c_test"):
            merge_lane.TestGraph.parse(GRAPH, TESTS + "//tools:c_test\n")


class RedMainTest(MergeFixture):
    """The broken-main rule: a red target on main blocks the merges it can
    change (docs/rules/process/broken-main-blocks-merges.md)."""

    def setUp(self):
        super().setUp()
        for path in ("tools/BUILD.bazel", "docs/BUILD.bazel"):
            write(os.path.join(self.main, path), "# build\n")
        git(self.main, "add", "tools", "docs")
        git(self.main, "commit", "-q", "-m", "1.1: build files")
        git(self.lane, "fetch", "-q", "origin", "main")
        git(self.lane, "checkout", "-q", "-b", "step-F2", "origin/main")
        self.graph = merge_lane.TestGraph.parse(GRAPH, TESTS)
        self.trace = trace_for(self.id())

    def merge(self, branch="step-F2", graph="default"):
        return merge_lane.merge_lane(
            self.env, "3", branch,
            graph=self.graph if graph == "default" else graph,
            trace=self.trace)

    def mark(self, target, owner="russ", step="F9"):
        merge_lane.mark_red(self.env, target, owner, step, trace=self.trace)

    def head(self):
        return git(self.main, "rev-parse", "HEAD")

    def test_refuses_a_merge_that_affects_a_red_target(self):
        self.mark("//tools:a_test")
        commit(self.lane, "1.2: change a", name="tools/a.cc")
        before = self.head()

        with self.assertRaises(merge_lane.Refusal) as caught:
            self.merge()

        text = str(caught.exception)
        for part in ("//tools:a_test", "tools/a.cc", "owner russ",
                     "step F9", "--clear-red"):
            self.assertIn(part, text)
        self.assertEqual(self.head(), before)

    def test_the_refusal_clears_only_the_targets_that_block(self):
        self.mark("//tools:a_test")
        self.mark("//tools:b_test")
        commit(self.lane, "1.2: change a", name="tools/a.cc")

        with self.assertRaises(merge_lane.Refusal) as caught:
            self.merge()

        text = str(caught.exception)
        self.assertIn("--clear-red //tools:a_test", text)
        self.assertNotIn("--clear-red //tools:b_test", text)

    def test_a_step_that_fixes_two_targets_marks_and_clears_both(self):
        self.mark("//tools:a_test")
        self.mark("//tools:b_test")
        merge_lane.clear_red(self.env, "//tools:a_test", trace=self.trace)
        merge_lane.clear_red(self.env, "//tools:b_test", trace=self.trace)

        self.assertEqual(merge_lane.red_targets(self.env), {})

    def test_merges_a_change_outside_the_red_targets_closure(self):
        self.mark("//tools:a_test")
        tip = commit(self.lane, "1.2: change b", name="tools/b.cc")

        self.merge()

        self.assertEqual(self.head(), tip)

    def test_the_fix_lands_though_it_affects_the_red_target(self):
        self.mark("//tools:a_test", step="F2")
        tip = commit(self.lane, "F2: fix a", name="tools/a.cc")

        self.merge()

        self.assertEqual(self.head(), tip)

    def test_the_fix_is_exempt_from_its_own_target_only(self):
        self.mark("//tools:a_test", step="F2")
        self.mark("//tools:b_test", step="F9")
        commit(self.lane, "F2: fix a", name="tools/a.cc")
        commit(self.lane, "F2: and touch b", name="tools/b.cc")

        with self.assertRaises(merge_lane.Refusal) as caught:
            self.merge()

        self.assertIn("//tools:b_test", str(caught.exception))
        self.assertNotIn("//tools:a_test", str(caught.exception))

    def test_refuses_a_change_of_a_global_input_while_anything_is_red(self):
        self.mark("//tools:b_test")
        commit(self.lane, "1.2: set a flag", name=".bazelrc")
        before = self.head()

        with self.assertRaises(merge_lane.Refusal) as caught:
            self.merge()

        for part in ("//tools:b_test", "global", ".bazelrc"):
            self.assertIn(part, str(caught.exception))
        self.assertEqual(self.head(), before)

    def test_every_global_input_blocks(self):
        self.mark("//tools:b_test")
        for name in ("MODULE.bazel", ".bazelversion",
                     ".github/workflows/ci.yml", "third_party/llvm/x.bzl"):
            git(self.lane, "reset", "-q", "--hard", "origin/main")
            commit(self.lane, "1.2: global", name=name)
            with self.assertRaisesRegex(merge_lane.Refusal, "global"):
                self.merge()

    def test_a_bzl_file_is_a_global_input_for_the_loads_the_graph_hides(self):
        self.mark("//tools:b_test")
        commit(self.lane, "1.2: macro", name="tools/macros.bzl")

        with self.assertRaisesRegex(merge_lane.Refusal, "macros.bzl"):
            self.merge()

    def test_a_changed_build_file_affects_the_tests_of_its_package(self):
        self.mark("//tools:b_test")
        commit(self.lane, "1.2: build", name="tools/BUILD.bazel", text="#\n")

        with self.assertRaisesRegex(merge_lane.Refusal, "//tools:b_test"):
            self.merge()

    def test_a_global_input_change_lands_when_nothing_is_red(self):
        tip = commit(self.lane, "1.2: set a flag", name=".bazelrc")

        self.merge()

        self.assertEqual(self.head(), tip)

    def test_refuses_a_docs_only_merge_that_affects_a_red_target(self):
        self.mark("//docs:plan_test")
        commit(self.lane, "1.2: plan", name="docs/plan.md")
        before = self.head()

        with self.assertRaises(merge_lane.Refusal) as caught:
            self.merge()

        text = str(caught.exception)
        for part in ("//docs:plan_test", "docs/plan.md", "owner russ",
                     "step F9", "--clear-red"):
            self.assertIn(part, text)
        self.assertEqual(self.head(), before)

    def test_a_docs_only_change_lands_when_its_reader_is_not_red(self):
        self.mark("//tools:a_test")
        tip = commit(self.lane, "1.2: plan", name="docs/plan.md")

        self.merge()

        self.assertEqual(self.head(), tip)

    def test_a_deleted_file_affects_what_read_it(self):
        commit(self.main, "1.1: a", name="tools/a.cc")
        git(self.lane, "fetch", "-q", "origin", "main")
        git(self.lane, "reset", "-q", "--hard", "origin/main")
        git(self.lane, "rm", "-q", "tools/a.cc")
        git(self.lane, "commit", "-q", "-m", "1.2: drop a")
        self.mark("//tools:a_test")

        with self.assertRaisesRegex(merge_lane.Refusal, "//tools:a_test"):
            self.merge()

    def test_a_file_in_a_directory_without_a_build_file_is_its_packages(self):
        self.mark("//tools:a_test")
        # //tools:sub/x.cc, which no rule reads.
        tip = commit(self.lane, "1.2: sub", name="tools/sub/x.cc")

        self.merge()

        self.assertEqual(self.head(), tip)

    def test_refuses_without_a_graph_when_something_is_red(self):
        self.mark("//tools:b_test")
        commit(self.lane, "1.2: change a", name="tools/a.cc")

        with self.assertRaisesRegex(merge_lane.Refusal, "test graph"):
            self.merge(graph=None)

    def test_needs_no_graph_when_nothing_is_red(self):
        tip = commit(self.lane, "1.2: change a", name="tools/a.cc")

        merge_lane.merge_lane(self.env, "3", "step-F2")

        self.assertEqual(self.head(), tip)

    def test_a_traced_merge_without_a_graph_is_refused(self):
        commit(self.lane, "1.2: change a", name="tools/a.cc")
        lines = []

        with self.assertRaisesRegex(merge_lane.Refusal, "trace.*test graph"):
            merge_lane.merge_lane(self.env, "3", "step-F2",
                                  trace=lines.append)

        self.assertEqual(lines, [])

    def test_a_bzl_file_under_docs_is_no_docs_only_change(self):
        self.mark("//tools:b_test")
        commit(self.lane, "1.2: a macro", name="docs/rules.bzl")

        with self.assertRaisesRegex(merge_lane.Refusal, "docs/rules.bzl"):
            self.merge()

    def test_a_build_file_under_docs_is_no_docs_only_change(self):
        self.mark("//tools:b_test")
        commit(self.lane, "1.2: a rule", name="docs/BUILD.bazel")

        with self.assertRaisesRegex(merge_lane.Refusal, "no test graph"):
            merge_lane.merge_lane(self.env, "3", "step-F2")

    def test_merges_after_the_target_is_cleared(self):
        self.mark("//tools:a_test", step="F2")
        commit(self.lane, "F2: fix a", name="tools/a.cc")
        self.merge()
        merge_lane.clear_red(self.env, "//tools:a_test", trace=self.trace)
        git(self.lane, "checkout", "-q", "-b", "step-F3")
        tip = commit(self.lane, "F3: change a again", name="tools/a.cc",
                     text="y\n")

        self.merge("step-F3")

        self.assertEqual(self.head(), tip)

    def test_a_refused_merge_lands_once_the_blocker_is_cleared(self):
        self.mark("//tools:a_test", step="F9")
        tip = commit(self.lane, "1.2: change a", name="tools/a.cc")
        with self.assertRaises(merge_lane.Refusal):
            self.merge()
        merge_lane.clear_red(self.env, "//tools:a_test", trace=self.trace)

        self.merge()

        self.assertEqual(self.head(), tip)


class RedRecordTest(MergeFixture):

    def path(self):
        return os.path.join(self.dashboard, "red_main.json")

    def test_marks_a_target_with_its_owner_and_step(self):
        merge_lane.mark_red(self.env, "//tools:a_test", "russ", "F9")

        with open(self.path(), encoding="utf-8") as f:
            self.assertEqual(
                json.load(f)["//tools:a_test"],
                {"owner": "russ", "step": "F9"})

    def test_keeps_the_other_targets_when_it_marks_one(self):
        merge_lane.mark_red(self.env, "//tools:a_test", "russ", "F9")
        merge_lane.mark_red(self.env, "//tools:b_test", "main", "F10")

        self.assertEqual(
            sorted(merge_lane.red_targets(self.env)),
            ["//tools:a_test", "//tools:b_test"])

    def test_refuses_a_target_that_is_already_marked(self):
        merge_lane.mark_red(self.env, "//tools:a_test", "russ", "F9")

        with self.assertRaisesRegex(merge_lane.Refusal, "already"):
            merge_lane.mark_red(self.env, "//tools:a_test", "main", "F10")

    def test_refuses_a_target_without_an_owner_or_a_step(self):
        for owner, step in (("", "F9"), ("russ", ""), (" ", "F9")):
            with self.assertRaisesRegex(merge_lane.Refusal, "owner"):
                merge_lane.mark_red(self.env, "//tools:a_test", owner, step)
        self.assertEqual(merge_lane.red_targets(self.env), {})

    def test_refuses_what_is_not_a_test_label(self):
        with self.assertRaisesRegex(merge_lane.Refusal, "label"):
            merge_lane.mark_red(self.env, "a_test", "russ", "F9")

    def test_clears_a_target(self):
        merge_lane.mark_red(self.env, "//tools:a_test", "russ", "F9")
        merge_lane.mark_red(self.env, "//tools:b_test", "russ", "F9")

        merge_lane.clear_red(self.env, "//tools:a_test")

        self.assertEqual(
            list(merge_lane.red_targets(self.env)), ["//tools:b_test"])

    def test_refuses_to_clear_a_target_that_is_not_marked(self):
        with self.assertRaisesRegex(merge_lane.Refusal, "not marked"):
            merge_lane.clear_red(self.env, "//tools:a_test")

    def test_refuses_a_record_that_is_not_json(self):
        write(self.path(), "{")

        with self.assertRaisesRegex(merge_lane.Refusal, "red_main.json"):
            merge_lane.red_targets(self.env)

    def test_refuses_an_entry_without_an_owner(self):
        write(self.path(), json.dumps({"//tools:a_test": {"step": "F9"}}))

        with self.assertRaisesRegex(merge_lane.Refusal, "owner"):
            merge_lane.red_targets(self.env)

    def test_no_record_is_nothing_red(self):
        self.assertEqual(merge_lane.red_targets(self.env), {})


class RedMainCliTest(MergeFixture):

    def run_main(self, argv):
        out, err = io.StringIO(), io.StringIO()
        status = merge_lane.main(argv, env=self.env, stdout=out, stderr=err)
        return status, out.getvalue(), err.getvalue()

    def test_marks_lists_and_clears(self):
        self.assertEqual(
            self.run_main(["--mark-red", "//tools:a_test", "--owner", "russ",
                           "--step", "F9"])[0], 0)
        status, out, err = self.run_main(["--list-red"])
        self.assertEqual((status, err), (0, ""))
        self.assertIn("//tools:a_test", out)
        self.assertIn("russ", out)
        self.assertIn("F9", out)

        self.assertEqual(
            self.run_main(["--clear-red", "//tools:a_test"])[0], 0)
        self.assertEqual(self.run_main(["--list-red"])[1], "no red targets\n")

    def test_a_mark_without_an_owner_exits_1(self):
        status, out, err = self.run_main(["--mark-red", "//tools:a_test"])

        self.assertEqual((status, out), (1, ""))
        self.assertIn("owner", err)

    def test_an_unreadable_graph_blocks_nothing_while_nothing_is_red(self):
        git(self.lane, "checkout", "-q", "-b", "step-F2")
        tip = commit(self.lane, "1.2: change a", name="tools/a.cc")

        status, out, err = self.run_main(
            ["--lane", "3", "--branch", "step-F2", "--test-graph",
             "/nonexistent/graph.xml", "--test-list", "/nonexistent/t.txt"])

        self.assertEqual((status, err), (0, ""))
        self.assertEqual(git(self.main, "rev-parse", "HEAD"), tip)

    def test_an_unreadable_graph_refuses_while_a_target_is_red(self):
        git(self.lane, "checkout", "-q", "-b", "step-F2")
        commit(self.lane, "1.2: change a", name="tools/a.cc")
        self.run_main(["--mark-red", "//tools:a_test", "--owner", "russ",
                       "--step", "F9"])

        status, out, err = self.run_main(
            ["--lane", "3", "--branch", "step-F2", "--test-graph",
             "/nonexistent/graph.xml", "--test-list", "/nonexistent/t.txt"])

        self.assertEqual(status, merge_lane.NO_ANSWER_STATUS)
        self.assertIn("cannot read the test graph", err)

    def test_a_runfiles_path_is_found_in_the_runfiles_tree(self):
        write(os.path.join(self.home, "runs/_main/tools/graph.xml"), GRAPH)

        found = merge_lane.runfile("_main/tools/graph.xml",
                                   {"RUNFILES_DIR": os.path.join(
                                       self.home, "runs")})

        self.assertEqual(found, os.path.join(
            self.home, "runs", "_main/tools/graph.xml"))

    def runfile_as_bazel_run(self, argv0, environ, relative=False):
        """`runfile` of the rlocationpath of a graph, started the way
        `bazel run` starts a py_binary: the main .py inside the runfiles
        tree as argv[0], RUNFILES_DIR unset, and the working directory the
        workspace directory of that tree (`relative`: argv[0] relative to
        the directory above the tree, which is then the working directory)."""
        tree = os.path.join(self.home, "bin/merge_lane.runfiles")
        write(os.path.join(tree, "_main/tools/test_graph"), GRAPH)
        main_py = "bin/merge_lane.runfiles/_main/tools/agents/merge_lane.py"
        if not relative:
            main_py = os.path.join(self.home, main_py)
        previous = os.getcwd()
        os.chdir(self.home if relative else os.path.join(tree, "_main"))
        try:
            with mock.patch.object(sys, "argv", [argv0 or main_py]):
                return merge_lane.runfile("_main/tools/test_graph", environ)
        finally:
            os.chdir(previous)

    def test_bazel_run_with_an_absolute_main_finds_the_runfiles(self):
        found = self.runfile_as_bazel_run(None, {})

        self.assertEqual(found, os.path.join(
            self.home, "bin/merge_lane.runfiles/_main/tools/test_graph"))

    def test_bazel_run_with_a_relative_main_finds_the_runfiles(self):
        tree = os.path.join(self.home, "bin/merge_lane.runfiles")
        found = self.runfile_as_bazel_run(None, {}, relative=True)

        self.assertTrue(os.path.exists(found), found)
        self.assertEqual(os.path.realpath(found), os.path.realpath(
            os.path.join(tree, "_main/tools/test_graph")))

    def test_bazel_run_with_the_runfiles_dir_set_finds_the_runfiles(self):
        """A guard: this passes on the code before the fix too."""
        tree = os.path.join(self.home, "bin/merge_lane.runfiles")
        found = self.runfile_as_bazel_run(None, {"RUNFILES_DIR": tree})

        self.assertEqual(found, os.path.join(tree, "_main/tools/test_graph"))

    def test_a_launcher_argv_finds_the_runfiles_next_to_it(self):
        """A guard: this passes on the code before the fix too."""
        found = self.runfile_as_bazel_run(
            os.path.join(self.home, "bin/merge_lane"), {})

        self.assertEqual(found, os.path.join(
            self.home, "bin/merge_lane.runfiles/_main/tools/test_graph"))

    def test_a_launcher_under_a_foreign_runfiles_directory_keeps_its_own(self):
        launcher = os.path.join(self.home,
                                "work/build.runfiles/bin/merge_lane")

        with mock.patch.object(sys, "argv", [launcher]):
            found = merge_lane.runfile("_main/tools/test_graph", {})

        self.assertEqual(found, launcher + ".runfiles/_main/tools/test_graph")

    def test_a_path_that_exists_is_kept(self):
        path = os.path.join(self.home, "graph.xml")
        write(path, GRAPH)

        self.assertEqual(merge_lane.runfile(path, {}), path)

    def test_a_merge_reads_the_graph_the_build_gave_it(self):
        write(os.path.join(self.main, "tools/BUILD.bazel"), "# build\n")
        git(self.main, "add", "tools")
        git(self.main, "commit", "-q", "-m", "1.1: build")
        git(self.lane, "fetch", "-q", "origin", "main")
        git(self.lane, "checkout", "-q", "-b", "step-F2", "origin/main")
        commit(self.lane, "1.2: change a", name="tools/a.cc")
        graph = os.path.join(self.home, "graph.xml")
        tests = os.path.join(self.home, "tests.txt")
        write(graph, GRAPH)
        write(tests, TESTS)
        self.run_main(["--mark-red", "//tools:a_test", "--owner", "russ",
                       "--step", "F9"])

        status, out, err = self.run_main(
            ["--lane", "3", "--branch", "step-F2", "--test-graph", graph,
             "--test-list", tests])

        self.assertEqual((status, out), (merge_lane.NO_ANSWER_STATUS, ""))
        self.assertIn("//tools:a_test", err)


class MergeTraceTest(MergeFixture):
    """The lines merge_lane writes for formal/MergeTrace.tla."""

    def setUp(self):
        super().setUp()
        for path in ("tools/BUILD.bazel", "docs/BUILD.bazel"):
            write(os.path.join(self.main, path), "# build\n")
        git(self.main, "add", "tools", "docs")
        git(self.main, "commit", "-q", "-m", "1.1: build")
        git(self.lane, "fetch", "-q", "origin", "main")
        git(self.lane, "checkout", "-q", "-b", "step-F2", "origin/main")
        self.lines = []

    def test_writes_the_lines_of_a_refusal_and_a_landing(self):
        graph = merge_lane.TestGraph.parse(GRAPH, TESTS)
        merge_lane.mark_red(self.env, "//tools:a_test", "russ", "F9",
                            trace=self.lines.append)
        commit(self.lane, "1.2: change a", name="tools/a.cc")
        with self.assertRaises(merge_lane.Refusal):
            merge_lane.merge_lane(self.env, "3", "step-F2", graph=graph,
                                  trace=self.lines.append)
        merge_lane.clear_red(self.env, "//tools:a_test",
                             trace=self.lines.append)
        merge_lane.merge_lane(self.env, "3", "step-F2", graph=graph,
                              trace=self.lines.append)

        self.assertEqual(self.lines, [
            {"s": "F9", "ev": "mark", "t": "//tools:a_test"},
            {"s": "F2", "ev": "refuse", "affects": ["//tools:a_test"],
             "global": False, "docs": False},
            {"s": "F9", "ev": "clear", "t": "//tools:a_test"},
            {"s": "F2", "ev": "land", "affects": ["//tools:a_test"],
             "global": False, "docs": False},
        ])

    def test_a_docs_only_merge_says_so(self):
        graph = merge_lane.TestGraph.parse(GRAPH, TESTS)
        commit(self.lane, "1.2: plan", name="docs/plan.md")

        merge_lane.merge_lane(self.env, "3", "step-F2", graph=graph,
                              trace=self.lines.append)

        self.assertEqual(self.lines, [
            {"s": "F2", "ev": "land", "affects": ["//docs:plan_test"],
             "global": False, "docs": True}])

    def test_a_file_tracer_appends_json_lines(self):
        path = os.path.join(self.home, "trace.jsonl")
        trace = merge_lane.file_tracer(path)

        trace({"s": "F2", "ev": "mark", "t": "//a:b"})
        trace({"s": "F2", "ev": "clear", "t": "//a:b"})

        with open(path, encoding="utf-8") as f:
            self.assertEqual(
                [json.loads(line)["ev"] for line in f], ["mark", "clear"])


class MainTest(MergeFixture):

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

    def test_a_missing_or_unreadable_batch_record_is_no_answer(self):
        # An innocent batch member must not be ejected for it (exit 3).
        missing = os.path.join(self.home, "none.json")
        unreadable = os.path.join(self.home, "bad.json")
        write(unreadable, "not json")
        for argv in (["--batch-record", missing, "--batch-repo", self.main],
                     ["--batch-record", unreadable, "--batch-repo", self.main],
                     ["--batch-record", unreadable]):
            with self.subTest(argv=argv):
                status, out, err = self.run_main(
                    ["--check", "--lane", "3", "--branch", "step-1"] + argv)
                self.assertEqual(status, merge_lane.NO_ANSWER_STATUS)
                self.assertIn("merge_lane:", err)

    def test_a_refusal_prints_its_reason_on_stderr_and_exits_1(self):
        git(self.lane, "checkout", "-q", "-b", "step-1")

        status, out, err = self.run_main(
            ["--lane", "3", "--branch", "step-1"])

        self.assertEqual((status, out), (1, ""))
        self.assertIn("nothing to merge", err)


class CheckTest(MergeFixture):
    """`--check`: what a real merge would refuse, with nothing changed."""

    def setUp(self):
        super().setUp()
        for path in ("tools/BUILD.bazel", "docs/BUILD.bazel"):
            write(os.path.join(self.main, path), "# build\n")
        git(self.main, "add", "tools", "docs")
        git(self.main, "commit", "-q", "-m", "1.1: build files")
        git(self.lane, "fetch", "-q", "origin", "main")
        git(self.lane, "checkout", "-q", "-b", "step-F2", "origin/main")
        self.graph_files = []
        for name, text in (("graph.xml", GRAPH), ("tests.txt", TESTS)):
            path = os.path.join(self.home, name)
            write(path, text)
            self.graph_files.append(path)

    def check(self, lane="3", branch="step-F2", graph=True):
        argv = ["--check", "--lane", lane, "--branch", branch]
        if graph:
            argv += ["--test-graph", self.graph_files[0],
                     "--test-list", self.graph_files[1]]
        out, err = io.StringIO(), io.StringIO()
        try:
            status = merge_lane.main(argv, env=self.env, stdout=out,
                                     stderr=err)
        except SystemExit as exit:  # argparse's usage error
            status = exit.code
        return status, out.getvalue(), err.getvalue()

    def state(self):
        """Everything a check must leave as it found it: the refs, HEAD, the
        index, git status including ignored files, and the names of all files
        below main (git's own, the object stores and the lanes included)."""
        snapshot = []
        for repo in (self.main, self.lane):
            snapshot.append(git(repo, "for-each-ref"))
            snapshot.append(git(repo, "rev-parse", "HEAD"))
            snapshot.append(git(repo, "status", "--porcelain", "--ignored"))
            snapshot.append(git(repo, "diff", "--cached", "--raw"))
        # Every file below main, the object stores and the other lanes
        # included: a fetch, or any write, into main or a lane shows.
        names = []
        for root, _, files in os.walk(self.main):
            names += [os.path.join(root, f) for f in files]
        snapshot.append(sorted(names))
        snapshot.append(sorted(os.listdir(self.dashboard))
                        if os.path.isdir(self.dashboard) else None)
        return snapshot

    def mark(self, target, step="F9"):
        merge_lane.mark_red(self.env, target, "russ", step)

    def test_a_branch_in_a_red_tests_closure_is_refused_and_changes_nothing(
            self):
        self.mark("//tools:a_test")
        commit(self.lane, "1.2: change a", name="tools/a.cc")
        before = self.state()

        status, out, err = self.check()

        self.assertEqual(status, merge_lane.NO_ANSWER_STATUS)
        for part in ("refused", "//tools:a_test", "tools/a.cc", "owner russ",
                     "step F9"):
            self.assertIn(part, out)
        self.assertEqual(err, "")
        self.assertEqual(self.state(), before)

    def test_a_branch_outside_the_closure_is_ok_and_changes_nothing(self):
        self.mark("//tools:a_test")
        commit(self.lane, "1.2: change b", name="tools/b.cc")
        before = self.state()

        status, out, err = self.check()

        self.assertEqual((status, err), (0, ""))
        self.assertIn("ok", out)
        self.assertNotIn("refused", out)
        self.assertEqual(self.state(), before)

    def test_a_global_input_is_reported_while_a_target_is_red(self):
        self.mark("//tools:b_test")
        commit(self.lane, "1.2: set a flag", name=".bazelrc")
        before = self.state()

        status, out, _ = self.check()

        self.assertEqual(status, merge_lane.NO_ANSWER_STATUS)
        for part in ("global", ".bazelrc", "//tools:b_test"):
            self.assertIn(part, out)
        self.assertEqual(self.state(), before)

    def test_a_dirty_main_checkout_is_reported(self):
        commit(self.lane, "1.2: change a", name="tools/a.cc")
        write(os.path.join(self.main, "tools/repo_shape.py"), "# edited\n")
        before = self.state()

        status, out, _ = self.check()

        self.assertEqual(status, merge_lane.NO_ANSWER_STATUS)
        self.assertIn("uncommitted", out)
        self.assertEqual(self.state(), before)

    def test_the_other_gates_of_a_real_merge_are_reported(self):
        commit(self.lane, "bad subject")
        commit(self.lane, "1.2: break the shape", name="SHAPE_BROKEN")
        before = self.state()

        status, out, _ = self.check()

        self.assertEqual(status, 1)
        self.assertIn("commit_subjects", out)
        self.assertIn("repo_shape", out)
        self.assertEqual(self.state(), before)

    def test_a_branch_main_has_moved_past_is_reported(self):
        commit(self.lane, "1.2: lane work")
        commit(self.main, "1.3: main work", name="other")
        before = self.state()

        status, out, _ = self.check()

        self.assertEqual(status, 1)
        self.assertIn("fast-forward", out)
        self.assertEqual(self.state(), before)

    def test_a_broken_tree_is_reported_with_a_branch_that_is_not_ff(self):
        commit(self.lane, "1.2: break the shape", name="SHAPE_BROKEN")
        commit(self.main, "1.3: main work", name="other")
        before = self.state()

        status, out, _ = self.check()

        self.assertEqual(status, 1)
        self.assertIn("fast-forward", out)
        self.assertIn("repo_shape", out)
        self.assertEqual(self.state(), before)

    def test_a_tag_is_no_branch_for_a_check_and_for_a_merge(self):
        commit(self.lane, "1.2: lane work")
        git(self.lane, "tag", "v1")

        status, out, _ = self.check(branch="v1")
        self.assertEqual(status, 1)
        self.assertIn("no branch v1", out)
        with self.assertRaisesRegex(merge_lane.Refusal, "no branch v1"):
            merge_lane.merge_lane(self.env, "3", "v1")

    def test_a_trace_without_a_graph_is_refused_as_a_merge_refuses_it(self):
        commit(self.lane, "1.2: change a", name="tools/a.cc")
        trace = os.path.join(self.home, "trace.jsonl")
        self.env.environ["DCFS_MERGE_TRACE"] = trace
        before = self.state()

        status, out, _ = self.check(graph=False)

        self.assertEqual(status, merge_lane.NO_ANSWER_STATUS)
        self.assertIn("trace", out)
        self.assertIn("test graph", out)
        self.assertEqual(self.state(), before)
        self.assertFalse(os.path.exists(trace))
        with self.assertRaisesRegex(merge_lane.Refusal, "trace.*test graph"):
            merge_lane.merge_lane(self.env, "3", "step-F2",
                                  trace=merge_lane.file_tracer(trace))

    def test_every_reason_is_listed_not_only_the_first(self):
        self.mark("//tools:a_test")
        commit(self.lane, "bad subject", name="tools/a.cc")
        commit(self.lane, "1.2: break the shape", name="SHAPE_BROKEN")
        write(os.path.join(self.main, "tools/repo_shape.py"), "# edited\n")
        before = self.state()

        status, out, _ = self.check()

        self.assertEqual(status, merge_lane.NO_ANSWER_STATUS)
        for part in ("uncommitted", "//tools:a_test", "commit_subjects",
                     "repo_shape"):
            self.assertIn(part, out)
        self.assertEqual(self.state(), before)

    def test_a_real_merge_still_refuses_for_the_first_reason_only(self):
        commit(self.lane, "bad subject", name="SHAPE_BROKEN")

        with self.assertRaises(merge_lane.Refusal) as caught:
            merge_lane.merge_lane(self.env, "3", "step-F2")

        self.assertIn("commit_subjects", str(caught.exception))
        self.assertNotIn("repo_shape", str(caught.exception))

    def test_an_untracked_file_the_branch_adds_is_reported(self):
        commit(self.lane, "1.2: add notes", name="notes/a.txt")
        commit(self.lane, "1.3: add dir", name="adir/x")
        write(os.path.join(self.main, "notes/a.txt"), "mine\n")
        write(os.path.join(self.main, "adir"), "a file where a dir comes\n")
        before = self.state()

        status, out, _ = self.check()

        self.assertEqual(status, merge_lane.NO_ANSWER_STATUS)
        self.assertIn("notes/a.txt", out)
        self.assertIn("adir", out)
        self.assertEqual(self.state(), before)
        with self.assertRaises(merge_lane.Refusal):
            merge_lane.merge_lane(self.env, "3", "step-F2")

    def test_a_nested_repository_the_branch_adds_a_file_in_is_reported(self):
        commit(self.lane, "1.2: add x", name="nested/x")
        nested = os.path.join(self.main, "nested")
        os.makedirs(nested)
        git(nested, "init", "-q")
        before = self.state()

        status, out, _ = self.check()

        self.assertEqual(status, merge_lane.NO_ANSWER_STATUS)
        self.assertIn("nested", out)
        self.assertEqual(self.state(), before)
        with self.assertRaises(merge_lane.Refusal):
            merge_lane.merge_lane(self.env, "3", "step-F2")

    def test_a_file_above_an_untracked_one_has_one_reason(self):
        commit(self.lane, "1.2: add a", name="a")
        write(os.path.join(self.main, "a/b"), "mine\n")

        status, out, _ = self.check()

        self.assertEqual(status, merge_lane.NO_ANSWER_STATUS)
        self.assertIn("1 reason:", out)
        self.assertNotIn("cannot tell", out)

    def test_an_empty_untracked_directory_that_breaks_repo_shape_is_reported(
            self):
        commit(self.lane, "1.2: change a", name="a.txt")
        os.makedirs(os.path.join(self.main, "SHAPE_BROKEN"))

        status, out, _ = self.check()

        self.assertEqual(status, 1)
        self.assertIn("repo_shape", out)
        with self.assertRaises(merge_lane.Refusal):
            merge_lane.merge_lane(self.env, "3", "step-F2")

    def test_lanes_are_not_copied(self):
        # repo_shape never reads lanes/ (gitignored, tens of GB on this
        # machine), so a lane that cannot be copied is no reason.
        commit(self.lane, "1.2: change a", name="a.txt")
        other = os.path.join(self.main, "lanes", "lane-4")
        os.makedirs(other)
        git(other, "init", "-q")
        os.mkfifo(os.path.join(other, "pipe"))

        status, out, _ = self.check()

        self.assertEqual((status, out[:3]), (0, "ok:"))

    def test_an_untracked_file_the_branch_does_not_add_is_no_reason(self):
        commit(self.lane, "1.2: change a", name="a.txt")
        write(os.path.join(self.main, "notes.txt"), "mine\n")
        before = self.state()

        status, out, _ = self.check()

        self.assertEqual((status, out[:3]), (0, "ok:"))
        self.assertEqual(self.state(), before)
        merge_lane.merge_lane(self.env, "3", "step-F2")

    def test_an_untracked_file_that_breaks_repo_shape_is_reported(self):
        commit(self.lane, "1.2: change a", name="a.txt")
        write(os.path.join(self.main, "SHAPE_BROKEN"), "x\n")
        before = self.state()

        status, out, _ = self.check()

        self.assertEqual(status, 1)
        self.assertIn("repo_shape", out)
        self.assertEqual(self.state(), before)
        with self.assertRaises(merge_lane.Refusal):
            merge_lane.merge_lane(self.env, "3", "step-F2")

    def test_an_ignored_file_that_breaks_repo_shape_is_reported(self):
        write(os.path.join(self.main, ".gitignore"), "SHAPE_BROKEN\n")
        git(self.main, "add", ".gitignore")
        git(self.main, "commit", "-q", "-m", "1.1: ignore")
        git(self.lane, "fetch", "-q", "origin", "main")
        git(self.lane, "reset", "-q", "--hard", "origin/main")
        commit(self.lane, "1.2: change a", name="a.txt")
        write(os.path.join(self.main, "SHAPE_BROKEN"), "x\n")
        before = self.state()

        status, out, _ = self.check()

        self.assertEqual(status, 1)
        self.assertIn("repo_shape", out)
        self.assertEqual(self.state(), before)
        with self.assertRaises(merge_lane.Refusal):
            merge_lane.merge_lane(self.env, "3", "step-F2")

    def test_an_untracked_file_that_cannot_be_copied_is_a_reason(self):
        commit(self.lane, "1.2: change a", name="a.txt")
        # A nested repository is one entry of git-ls-files(1) --others,
        # copied as a tree; shutil.copyfile raises SpecialFileError on a
        # named pipe, which fails the copy.
        os.makedirs(os.path.join(self.main, "nested"))
        git(os.path.join(self.main, "nested"), "init", "-q")
        os.mkfifo(os.path.join(self.main, "nested", "pipe"))
        before = self.state()

        status, out, _ = self.check()

        self.assertEqual(status, merge_lane.NO_ANSWER_STATUS)
        self.assertIn("nested/", out)
        self.assertIn("cannot tell", out)
        self.assertEqual(self.state(), before)

    def test_a_lane_that_is_no_git_repository_is_a_reason(self):
        shutil.rmtree(os.path.join(self.main, "lanes", "lane-3"))
        os.makedirs(os.path.join(self.main, "lanes", "lane-3"))

        # The lane sits inside main's tree here, so git would find main's
        # repository above it; the ceiling stops the search at lanes/
        # (git(1), GIT_CEILING_DIRECTORIES).
        with mock.patch.dict(os.environ, {"GIT_CEILING_DIRECTORIES":
                                          os.path.join(self.main, "lanes")}):
            status, out, err = self.check()

        self.assertEqual(status, merge_lane.NO_ANSWER_STATUS)
        self.assertTrue(out.startswith("refused:"), out)
        self.assertEqual(err, "")

    def test_a_missing_branch_or_lane_is_reported(self):
        status, out, _ = self.check(branch="step-none")
        self.assertEqual(status, 1)
        self.assertIn("step-none", out)

        status, out, _ = self.check(lane="9")
        self.assertEqual(status, 1)
        self.assertIn("lane-9", out)

    def test_a_dirty_main_checkout_is_no_answer_not_a_defect(self):
        commit(self.lane, "1.2: lane work")
        write(os.path.join(self.main, "tools/repo_shape.py"), "# edited\n")

        reasons = merge_lane.check_lane(self.env, "3", "step-1")

        self.assertEqual(merge_lane.NO_ANSWER_STATUS, reasons.status())

    def test_a_defect_of_the_tree_keeps_status_one(self):
        refusal = merge_lane.Refusal("commit subjects refuse step-1")
        reasons = merge_lane.Reasons()
        reasons.add(refusal)

        self.assertEqual(1, reasons.status())
        self.assertEqual(0, merge_lane.Reasons().status())
        reasons.add(merge_lane.MemberDrift("queued member changed: b"))
        self.assertEqual(merge_lane.DRIFT_STATUS, reasons.status())
        reasons.add(merge_lane.NoAnswer("git failed"))
        self.assertEqual(merge_lane.DRIFT_STATUS, reasons.status())


class PremergeTest(lane_fixture.LaneFixture):
    """A merge needs a passing pre-merge record for the tree it lands
    (tools/agents/README.md, "The pre-merge record")."""

    TESTS = {"small": {"executed": 3, "cached": 2},
             "medium": {"executed": 0, "cached": 4}}

    def setUp(self):
        super().setUp()
        git(self.lane, "checkout", "-q", "-b", "step-1")
        # ReviewGateTest is the test of the review verdict's gate.
        patch = mock.patch.object(merge_lane, "check_review")
        patch.start()
        self.addCleanup(patch.stop)

    def merge(self):
        return merge_lane.merge_lane(self.env, "3", "step-1")

    def tree(self):
        return git(self.lane, "rev-parse", "HEAD^{tree}")

    def coverage_part(self, **changes):
        """The diff-coverage part of a good run of the lane: the changed C++
        of main..HEAD, every line covered, the tool's `ok`."""
        files = [f for f in git(self.lane, "diff", "--name-only",
                                "--no-renames", "main", "HEAD").split()
                 if f.startswith(CODE_PREFIXES)
                 and f.endswith((".cc", ".h"))]
        part = {
            "version": COVERAGE_VERSION, "marker": True,
            "tree": self.tree(), "tip": git(self.lane, "rev-parse", "HEAD"),
            "base": git(self.main, "rev-parse", "HEAD"),
            "changed_cc": files, "changed_lines": 2 * len(files),
            "verdict": "ok" if files else "none",
            "tool_exit": 0 if files else None,
            "tool_last_line": "diff_coverage: ok: %d changed lines checked, "
            "none uncovered" % (2 * len(files)), "no_record": [],
            "tests": ["//dcfs:a_test"] if files else [], "lcov": {},
            "policy": "run", "reason": None}
        part.update(changes)
        return part

    def record(self, tree=None, drop=(), part=None, **changes):
        """Writes the record of `tree` (the lane's), changed by `changes`,
        without the keys of `drop`: the 9 tests of TESTS listed and run, and
        the diff-coverage part of a good run (`part`: what differs in it)."""
        tree = tree or self.tree()
        record = dict({
            "tree": tree, "commit": git(self.lane, "rev-parse", "HEAD"),
            "result": "pass", "date": "2026-10-30T00:00:00Z",
            "command": premerge.COMMAND, "tests": self.TESTS,
            "listed": 9, "executed": 9, "skipped": 0, "marker": True,
            "coverage": self.coverage_part(**(part or {}))}, **changes)
        for key in drop:
            del record[key]
        write(premerge.record_path(self.env.dashboard_dir, tree),
              json.dumps(record))

    def refused(self):
        before = git(self.main, "rev-parse", "HEAD")
        with self.assertRaises(merge_lane.Refusal) as caught:
            self.merge()
        self.assertEqual(git(self.main, "rev-parse", "HEAD"), before)
        return str(caught.exception)

    def test_refuses_a_code_merge_without_a_record_naming_the_command(self):
        commit(self.lane, "1.2: lane work", name="dcfs/a.cc")

        message = self.refused()

        self.assertIn("pre-merge", message)
        self.assertIn(self.tree()[:12], message)
        self.assertIn("cd " + self.lane, message)
        self.assertIn(premerge.COMMAND, message)
        self.assertIn(">| .review/", message)

    def test_refuses_a_record_for_another_tree(self):
        commit(self.lane, "1.2: lane work", name="dcfs/a.cc")
        other = git(self.main, "rev-parse", "HEAD^{tree}")
        self.record(tree=other)

        self.assertIn("pre-merge", self.refused())

    def test_refuses_a_record_that_is_not_a_pass_of_counted_tests(self):
        commit(self.lane, "1.2: lane work", name="dcfs/a.cc")
        for changes in ({"result": "fail"}, {"result": None},
                        {"tests": "unknown"}, {"tests": {}},
                        {"tests": {"small": {"executed": 0, "cached": 0}}},
                        {"tree": "somebody else's"}):
            with self.subTest(changes=changes):
                self.record(**changes)
                self.assertIn("pre-merge", self.refused())

    def test_refuses_a_record_that_is_not_json_or_not_a_map(self):
        commit(self.lane, "1.2: lane work", name="dcfs/a.cc")
        for text in ("{not json", "[1]", "null", ""):
            with self.subTest(text=text):
                write(premerge.record_path(self.env.dashboard_dir,
                                           self.tree()), text)
                self.assertIn("pre-merge", self.refused())

    def test_refuses_a_record_that_cannot_be_read(self):
        commit(self.lane, "1.2: lane work", name="dcfs/a.cc")
        # The path exists and is no file: open() raises IsADirectoryError, an
        # OSError that is not FileNotFoundError.
        os.makedirs(premerge.record_path(self.env.dashboard_dir, self.tree()))

        message = self.refused()

        self.assertIn("pre-merge", message)
        self.assertIn("cannot be read", message)
        self.assertIn(premerge.COMMAND, message)

    def trace_events(self):
        path = self.env.environ[EVIDENCE_TRACE_ENV]
        if not os.path.exists(path):
            return []
        with open(path, encoding="utf-8") as f:
            return [json.loads(line) for line in f]

    def refused_and_traced(self):
        """The refusal's text and the events the check traced for it."""
        self.env.environ[EVIDENCE_TRACE_ENV] = os.path.join(
            self.home, "evidence.jsonl")
        message = self.refused()
        return message, self.trace_events()

    def assert_no_answer(self, shape):
        """The merge is refused for `shape`: the message names the rule and
        the shape, and the trace says check_refuse with that reason."""
        message, events = self.refused_and_traced()
        self.assertIn(FAIL_NO_ANSWER, message)
        self.assertIn("`%s`" % shape, message)
        self.assertEqual(
            [(e["ev"], e.get("reason")) for e in events],
            [("check_refuse", shape)])
        self.assertEqual(events[0]["s"], "1")
        self.assertEqual(events[0]["tree"], self.tree())
        return message

    def test_refuses_an_empty_listing(self):
        commit(self.lane, "1.2: lane work", name="dcfs/a.cc")
        self.record(listed=0, executed=0, tests={})

        self.assert_no_answer("empty")

    def test_refuses_an_empty_listing_whatever_the_counts_of_sizes_say(self):
        commit(self.lane, "1.2: lane work", name="dcfs/a.cc")
        self.record(listed=0, executed=0)

        self.assert_no_answer("empty")

    def test_refuses_fewer_results_than_listed(self):
        commit(self.lane, "1.2: lane work", name="dcfs/a.cc")
        for listed, executed in ((19, 18), (19, 0), (9, 10)):
            with self.subTest(listed=listed, executed=executed):
                self.record(listed=listed, executed=executed)
                self.assert_no_answer("count_mismatch")
                os.unlink(self.env.environ[EVIDENCE_TRACE_ENV])

    def test_merges_a_fully_cached_run_whose_results_are_all_listed(self):
        # "Executed 0 out of 19 tests: 19 tests pass" is 19 results.
        tip = commit(self.lane, "1.2: lane work", name="dcfs/a.cc")
        self.record(listed=19, executed=19,
                    tests={"small": {"executed": 0, "cached": 19}})
        self.env.environ[EVIDENCE_TRACE_ENV] = os.path.join(
            self.home, "evidence.jsonl")

        self.merge()

        self.assertEqual(git(self.main, "rev-parse", "HEAD"), tip)
        self.assertEqual(
            [(e["ev"], e["tree"]) for e in self.trace_events()],
            [("check_accept", git(self.main, "rev-parse", "HEAD^{tree}"))])

    def test_refuses_a_record_without_the_completion_marker(self):
        # A run killed before the gate wrote the marker.
        commit(self.lane, "1.2: lane work", name="dcfs/a.cc")
        for how in ({"drop": ("marker",)}, {"marker": False}):
            with self.subTest(how=how):
                self.record(**how)
                self.assert_no_answer("no_marker")
                os.unlink(self.env.environ[EVIDENCE_TRACE_ENV])

    def test_refuses_the_evidence_of_a_tree_main_has_moved_past(self):
        # The lane passed on its tree; main then took another change, and the
        # lane rebased: the tree to fast-forward to is not the tree that ran.
        commit(self.lane, "1.2: lane work", name="dcfs/a.cc")
        self.record()
        commit(self.main, "1.2: other work", name="dcfs/other.cc")
        git(self.lane, "fetch", "-q", self.main, "main")
        git(self.lane, "rebase", "-q", "FETCH_HEAD")

        message = self.assert_no_answer("stale_tree")
        self.assertIn(self.tree()[:12], message)

    def test_refuses_a_file_that_holds_the_record_of_another_tree(self):
        commit(self.lane, "1.2: lane work", name="dcfs/a.cc")
        # A file in the tree's place that is the record of another tree.
        self.record(tree=self.tree())
        path = premerge.record_path(self.env.dashboard_dir, self.tree())
        with open(path, encoding="utf-8") as f:
            record = json.load(f)
        record["tree"] = git(self.main, "rev-parse", "HEAD^{tree}")
        write(path, json.dumps(record))

        self.assert_no_answer("stale_tree")

    def test_refuses_a_record_that_does_not_parse(self):
        commit(self.lane, "1.2: lane work", name="dcfs/a.cc")
        for text in ("{not json", "[1]", "null", ""):
            with self.subTest(text=text):
                write(premerge.record_path(self.env.dashboard_dir,
                                           self.tree()), text)
                self.assert_no_answer("unparseable")
                os.unlink(self.env.environ[EVIDENCE_TRACE_ENV])

    def test_refuses_a_count_that_is_no_count(self):
        # A record valid in all else (a pass, this tree, the marker), so that
        # the count is the only defect and the check that names it runs.
        commit(self.lane, "1.2: lane work", name="dcfs/a.cc")
        for listed in ("9", -1, True, None, 9.0):
            with self.subTest(listed=listed):
                self.record(listed=listed)
                message = self.assert_no_answer("unparseable")
                self.assertIn("test counts are unknown", message)
                os.unlink(self.env.environ[EVIDENCE_TRACE_ENV])

    def test_refuses_a_record_that_cannot_be_read_as_unparseable(self):
        commit(self.lane, "1.2: lane work", name="dcfs/a.cc")
        os.makedirs(premerge.record_path(self.env.dashboard_dir, self.tree()))

        self.assert_no_answer("unparseable")

    def test_a_merge_that_is_accepted_traces_check_accept_once(self):
        tip = commit(self.lane, "1.2: lane work", name="dcfs/a.cc")
        self.record()
        self.env.environ[EVIDENCE_TRACE_ENV] = os.path.join(
            self.home, "evidence.jsonl")

        self.merge()

        self.assertEqual(
            [{k: e.get(k) for k in ("s", "ev", "tree")}
             for e in self.trace_events()],
            [{"s": "1", "ev": "check_accept", "tree": self.tree()}])
        self.assertEqual(git(self.main, "rev-parse", "HEAD"), tip)

    def test_a_merge_of_docs_only_traces_check(self):
        commit(self.lane, "1.2: plan", name="docs/plan/notes/x.md")
        self.record()
        self.env.environ[EVIDENCE_TRACE_ENV] = os.path.join(
            self.home, "evidence.jsonl")

        self.merge()

        self.assertEqual(
            [{k: e.get(k) for k in ("s", "ev", "tree")}
             for e in self.trace_events()],
            [{"s": "1", "ev": "check_accept", "tree": self.tree()}])

    def test_a_refused_docs_merge_traces_check_refuse(self):
        commit(self.lane, "1.2: plan", name="docs/plan/notes/x.md")
        self.env.environ[EVIDENCE_TRACE_ENV] = os.path.join(
            self.home, "evidence.jsonl")

        self.refused()

        self.assertEqual(
            [{k: e.get(k) for k in ("s", "ev", "reason", "tree")}
             for e in self.trace_events()],
            [{"s": "1", "ev": "check_refuse", "reason": "stale_tree",
              "tree": self.tree()}])

    def test_the_check_traces_nothing(self):
        # --check decides nothing: no event for the model's merge.
        commit(self.lane, "1.2: lane work", name="dcfs/a.cc")
        self.env.environ[EVIDENCE_TRACE_ENV] = os.path.join(
            self.home, "evidence.jsonl")

        merge_lane.check_lane(self.env, "3", "step-1")
        self.record()
        merge_lane.check_lane(self.env, "3", "step-1")

        self.assertEqual(self.trace_events(), [])

    def test_without_the_switch_nothing_is_traced(self):
        commit(self.lane, "1.2: lane work", name="dcfs/a.cc")
        self.refused()
        self.record()
        self.merge()

        self.assertFalse(os.path.exists(
            os.path.join(self.home, "evidence.jsonl")))

    def test_merges_a_code_change_whose_tree_has_a_passing_record(self):
        tip = commit(self.lane, "1.2: lane work", name="dcfs/a.cc")
        self.record()

        self.merge()

        self.assertEqual(git(self.main, "rev-parse", "HEAD"), tip)

    def test_the_record_belongs_to_the_tree_not_to_the_commit(self):
        commit(self.lane, "1.2: lane work", name="dcfs/a.cc")
        self.record()
        git(self.lane, "commit", "-q", "--amend", "-m", "1.2: reworded")
        tip = git(self.lane, "rev-parse", "HEAD")

        self.merge()

        self.assertEqual(git(self.main, "rev-parse", "HEAD"), tip)

    def test_a_later_commit_needs_its_own_record(self):
        commit(self.lane, "1.2: lane work", name="dcfs/a.cc")
        self.record()
        commit(self.lane, "1.2: more work", name="dcfs/b.cc")

        self.assertIn("pre-merge", self.refused())

    def test_a_change_of_docs_only_without_a_record_is_refused(self):
        commit(self.lane, "1.2: plan", name="docs/plan/notes/x.md")

        self.assertIn("pre-merge", self.refused())

    def test_merges_a_change_of_docs_only_with_a_passing_record(self):
        tip = commit(self.lane, "1.2: plan", name="docs/plan/notes/x.md")
        self.record()

        self.merge()

        self.assertEqual(git(self.main, "rev-parse", "HEAD"), tip)

    def test_a_docs_build_file_or_a_markdown_file_outside_docs_is_code(self):
        # is_docs is the broken-main rule's classification (the trace's
        # "docs" field): a BUILD file or .bzl file is a build input
        # wherever it is, and tests read the README files outside docs/.
        # The record check does not classify: every merge needs a record.
        for name in ("docs/BUILD.bazel", "docs/rules.bzl",
                     "tools/agents/README.md"):
            with self.subTest(name=name):
                git(self.lane, "reset", "-q", "--hard", "main")
                commit(self.lane, "1.2: work", name=name)
                self.assertIn("pre-merge", self.refused())

    def test_a_change_of_docs_and_code_needs_a_record(self):
        commit(self.lane, "1.2: plan", name="docs/plan/notes/x.md")
        commit(self.lane, "1.2: lane work", name="dcfs/a.cc")

        self.assertIn("pre-merge", self.refused())

    def test_the_check_reports_the_missing_record_and_changes_nothing(self):
        commit(self.lane, "1.2: lane work", name="dcfs/a.cc")

        reasons = merge_lane.check_lane(self.env, "3", "step-1")
        self.assertEqual(len([r for r in reasons if "pre-merge" in r]), 1)
        self.assertFalse(os.path.exists(
            os.path.join(self.env.dashboard_dir, "premerge")))

        self.record()
        self.assertEqual(
            [r for r in merge_lane.check_lane(self.env, "3", "step-1")
             if "pre-merge" in r], [])

    # The diff-coverage part (tools/agents/README.md, "The pre-merge record"):
    # a merge that changes C++ needs the part, taken on this tree, whose
    # tool said ok.

    def cpp_commit(self):
        commit(self.lane, "1.2: lane work", name="dcfs/a.cc")

    def test_a_good_coverage_part_lets_the_merge_land_and_traces_accept(self):
        tip = commit(self.lane, "1.2: lane work", name="dcfs/a.cc")
        self.record()
        self.env.environ[EVIDENCE_TRACE_ENV] = os.path.join(
            self.home, "evidence.jsonl")

        self.merge()

        self.assertEqual(git(self.main, "rev-parse", "HEAD"), tip)
        self.assertEqual([e["ev"] for e in self.trace_events()],
                         ["check_accept"])

    def test_refuses_cpp_whose_record_has_no_coverage_part(self):
        # A record of the F277/F277b code, which wrote none.
        self.cpp_commit()
        self.record(drop=("coverage",))

        message = self.assert_no_answer("coverage_missing")

        self.assertIn("diff-coverage part", message)
        self.assertIn(premerge.COMMAND, message)

    def test_merges_a_record_without_a_coverage_part_when_no_cpp_changed(self):
        tip = commit(self.lane, "1.2: lane work", name="tools/x.py")
        self.record(drop=("coverage",))

        self.merge()

        self.assertEqual(git(self.main, "rev-parse", "HEAD"), tip)

    def test_a_merge_that_only_deletes_cpp_needs_no_coverage(self):
        # The gate leaves a deleted file out of the part's changed_cc
        # (changed_code); the merge must leave it out of what it asks.
        commit(self.main, "1.1: main has C++", name="dcfs/gone.cc")
        git(self.lane, "fetch", "-q", self.main, "main")
        git(self.lane, "rebase", "-q", "FETCH_HEAD")
        git(self.lane, "rm", "-q", "dcfs/gone.cc")
        git(self.lane, "commit", "-q", "-m", "1.2: delete it")
        tip = git(self.lane, "rev-parse", "HEAD")
        self.record(part={"changed_cc": [], "changed_lines": 0,
                          "verdict": "none", "tool_exit": None,
                          "tool_last_line": None, "tests": [],
                          "base": git(self.main, "rev-parse", "HEAD")})

        self.merge()

        self.assertEqual(git(self.main, "rev-parse", "HEAD"), tip)

    def test_a_part_that_found_cpp_does_not_block_a_merge_without_any(self):
        # The part is for the range the lane's base opens; the merge is
        # judged on its own changed files.
        tip = commit(self.lane, "1.2: lane work", name="tools/x.py")
        self.record(part={"verdict": "uncovered", "tool_exit": 1,
                          "changed_cc": ["dcfs/other.cc"]})

        self.merge()

        self.assertEqual(git(self.main, "rev-parse", "HEAD"), tip)

    def test_refuses_a_part_without_its_marker_or_unreadable(self):
        self.cpp_commit()
        for part in ({"marker": False}, {"marker": None}, {"version": 0},
                     {"version": True},
                     {"verdict": "great"}, {"changed_lines": "2"},
                     {"changed_cc": "dcfs/a.cc"}):
            with self.subTest(part=part):
                self.record(part=part)
                self.assert_no_answer("coverage_missing")
                os.unlink(self.env.environ[EVIDENCE_TRACE_ENV])

    def test_refuses_a_part_that_is_not_a_map(self):
        self.cpp_commit()
        for part in (None, "ok", [1], 3):
            with self.subTest(part=part):
                self.record(coverage=part)
                self.assert_no_answer("coverage_missing")
                os.unlink(self.env.environ[EVIDENCE_TRACE_ENV])

    def test_refuses_uncovered_changed_lines_with_the_tools_last_line(self):
        self.cpp_commit()
        last = "diff_coverage: FAIL: 3 uncovered (lines 1, branches 2, " \
               "files 0) among 2 changed lines"
        self.record(part={"verdict": "uncovered", "tool_exit": 1,
                          "tool_last_line": last})

        message = self.assert_no_answer("uncovered")

        self.assertIn(last, message)

    def test_refuses_a_changed_cc_the_report_has_no_record_of(self):
        self.cpp_commit()
        self.record(part={"verdict": "uncovered", "tool_exit": 1,
                          "no_record": ["dcfs/a.cc"]})

        message = self.assert_no_answer("no_lcov_record")

        self.assertIn("dcfs/a.cc", message)

    def test_a_missing_record_is_refused_even_when_the_tool_said_ok(self):
        self.cpp_commit()
        self.record(part={"no_record": ["dcfs/a.cc"]})

        self.assert_no_answer("no_lcov_record")

    def test_refuses_a_tool_error(self):
        self.cpp_commit()
        for part in ({"verdict": "error", "tool_exit": 2},
                     {"verdict": "error", "tool_exit": None,
                      "reason": "bazel coverage exited with status 3"}):
            with self.subTest(part=part):
                self.record(part=part)
                self.assert_no_answer("coverage_error")
                os.unlink(self.env.environ[EVIDENCE_TRACE_ENV])

    def test_refuses_deferred_coverage_for_it_is_not_available_yet(self):
        self.cpp_commit()
        self.record(part={"verdict": "deferred", "tool_exit": None,
                          "policy": "defer", "reason": "core dcfs/a.cc"})

        message = self.assert_no_answer("coverage_deferred")

        self.assertIn("deferred coverage is not available yet", message)

    def test_refuses_a_part_taken_on_another_tree(self):
        self.cpp_commit()
        self.record(part={"tree": git(self.main, "rev-parse", "HEAD^{tree}")})

        self.assert_no_answer("coverage_stale")

    def test_refuses_a_part_whose_base_is_not_the_merge_base_of_main(self):
        self.cpp_commit()
        main = git(self.main, "rev-parse", "HEAD")
        tip = git(self.lane, "rev-parse", "HEAD")
        for base in (tip, "0" * 40, "not a commit", main[:12]):
            with self.subTest(base=base):
                self.record(part={"base": base})
                message = self.assert_no_answer("coverage_stale_base")
                # It names the base it has and the base it should have.
                self.assertIn(base[:12], message)
                self.assertIn(main[:12], message)
                os.unlink(self.env.environ[EVIDENCE_TRACE_ENV])

    def test_refuses_a_part_whose_base_is_before_main(self):
        # The lane's origin/main was older than main: the range is larger
        # than merge-base(main, tip)..tip, so it is not the change that
        # lands (premerge.cover_into fetches main before it measures).
        base = git(self.main, "rev-parse", "HEAD")
        main = commit(self.main, "1.2: main moves", name="docs/x.md")
        git(self.lane, "fetch", "-q", self.main, "main")
        git(self.lane, "rebase", "-q", "FETCH_HEAD")
        commit(self.lane, "1.3: lane work", name="dcfs/a.cc")
        self.record(part={"base": base})

        message = self.assert_no_answer("coverage_stale_base")

        self.assertIn(base[:12], message)
        self.assertIn(main[:12], message)

    def test_refuses_a_stale_base_even_when_the_tree_is_the_same(self):
        # The tree key cannot tell: main took a commit that changes no file,
        # and the lane's rebase on it keeps the tree the part is of. The part
        # was taken from the commit before it.
        self.cpp_commit()
        tree = self.tree()
        base = git(self.main, "rev-parse", "HEAD")
        git(self.main, "commit", "-q", "--allow-empty", "-m", "1.2: empty")
        git(self.lane, "fetch", "-q", self.main, "main")
        git(self.lane, "rebase", "-q", "FETCH_HEAD")
        self.assertEqual(self.tree(), tree)
        self.record(part={"base": base})

        self.assert_no_answer("coverage_stale_base")

    def test_accepts_a_part_whose_base_is_main_after_main_moved(self):
        commit(self.main, "1.2: main moves", name="docs/x.md")
        git(self.lane, "fetch", "-q", self.main, "main")
        git(self.lane, "rebase", "-q", "FETCH_HEAD")
        tip = commit(self.lane, "1.3: lane work", name="dcfs/a.cc")
        self.record(part={"base": git(self.main, "rev-parse", "HEAD")})

        self.merge()

        self.assertEqual(git(self.main, "rev-parse", "HEAD"), tip)

    def test_refuses_a_part_that_misses_a_changed_cpp_file(self):
        commit(self.lane, "1.2: lane work", name="dcfs/a.cc")
        commit(self.lane, "1.3: more", name="dcfs/b.cc")
        self.record(part={"changed_cc": ["dcfs/a.cc"], "changed_lines": 2})

        self.assert_no_answer("coverage_stale")

    def test_the_coverage_part_is_checked_after_the_listing(self):
        # The presubmit evidence is judged first: its shape is named.
        self.cpp_commit()
        self.record(listed=0, executed=0, tests={},
                    part={"verdict": "uncovered", "tool_exit": 1})

        self.assert_no_answer("empty")

    def test_the_check_reports_the_coverage_reasons_and_changes_nothing(self):
        self.cpp_commit()
        self.record(part={"verdict": "uncovered", "tool_exit": 1})

        reasons = merge_lane.check_lane(self.env, "3", "step-1")

        self.assertEqual(len([r for r in reasons if "`uncovered`" in r]), 1)
        self.record()
        self.assertEqual(
            [r for r in merge_lane.check_lane(self.env, "3", "step-1")
             if "pre-merge" in r], [])

    def test_a_record_the_gate_wrote_with_its_coverage_is_accepted(self):
        # The gate's writer and merge_lane's reader agree on the part.
        write(os.path.join(self.lane, "MODULE.bazel"), "")
        write(os.path.join(self.lane, "docs", "coverage.md"),
              "## Exempt changed lines\n\n| File | Text | Reason |\n"
              "|---|---|---|\n")
        write(os.path.join(self.lane, ".github", "ci", "filter_lcov.sh"),
              open(os.path.join(os.path.dirname(os.path.abspath(
                  premerge.__file__)), "..", "..", ".github", "ci",
                  "filter_lcov.sh"), encoding="utf-8").read())
        commit(self.lane, "1.2: lane work", name="dcfs/a.cc",
               text="int a;\nint b;\n")
        tip = git(self.lane, "rev-parse", "HEAD")
        bep = os.path.join(self.home, "bep.json")
        write(bep, "".join(json.dumps(e) + "\n" for e in (
            {"id": {"targetConfigured": {"label": "//a:t"}},
             "configured": {"testSize": "SMALL"}},
            {"id": {"testSummary": {"label": "//a:t"}},
             "testSummary": {"totalRunCount": 1,
                             "overallStatus": "PASSED"}},
        )))
        git(self.lane, "add", "-A")
        git(self.lane, "commit", "-q", "-m", "1.3: workspace")
        tip = git(self.lane, "rev-parse", "HEAD")

        def bazel(args, capture):
            if args[0] == "info":
                return 0, os.path.join(self.home, "out") + "\n"
            if args[0] == "coverage":
                write(os.path.join(self.home, "out", "_coverage",
                                   "_coverage_report.dat"),
                      "SF:dcfs/a.cc\nDA:1,1\nDA:2,1\nLF:2\nLH:2\n"
                      "end_of_record\n")
                return 0, ""
            return 0, "diff_coverage: ok: 2 changed lines checked, none " \
                "uncovered\n"

        run = premerge.Run(self.lane, self.env.dashboard_dir)
        run.finish(0, bep)
        part, _ = run.cover(bazel, lambda changed: ["//dcfs:a_test"])
        self.assertEqual(part["verdict"], "ok", part)
        self.merge()

        self.assertEqual(git(self.main, "rev-parse", "HEAD"), tip)

    def test_a_record_the_gate_wrote_is_one_the_merge_accepts(self):
        # The two halves agree on the directory, the name and the shape.
        write(os.path.join(self.lane, "MODULE.bazel"), "")
        git(self.lane, "add", "MODULE.bazel")
        git(self.lane, "commit", "-q", "-m", "1.2: workspace")
        tip = git(self.lane, "rev-parse", "HEAD")
        bep = os.path.join(self.home, "bep.json")
        write(bep, "".join(json.dumps(e) + "\n" for e in (
            {"id": {"targetConfigured": {"label": "//a:t"}},
             "configured": {"testSize": "SMALL"}},
            {"id": {"testSummary": {"label": "//a:t"}},
             "testSummary": {"totalRunCount": 1, "overallStatus": "PASSED"}},
        )))

        premerge.Run(self.lane, self.env.dashboard_dir).finish(0, bep)
        self.merge()

        self.assertEqual(git(self.main, "rev-parse", "HEAD"), tip)


class BatchGateTest(lane_fixture.LaneFixture):
    """Real member reviews and combined-tree evidence, no mocked gates."""

    def setUp(self):
        super().setUp()
        old_base = commit(
            self.main, "1.1: grant the fixture reviewer a deciding seat",
            name=review_verdict.GRANT_TABLE,
            text="model\tgranted\twords\tends\n"
                 "fixture-reviewer\t2026-11-21\truss, 2026-11-21 fixture"
                 "\tslice-screen\n")
        commit(self.main, "1.1: independent main movement", name="new-base")
        git(self.lane, "fetch", "--quiet", "origin")
        self.base = git(self.main, "rev-parse", "HEAD")
        self.other = os.path.join(self.env.lanes_root, "lane-4")
        git(self.home, "clone", "--quiet", self.main, self.other)
        self.workspace = os.path.join(self.home, "batch")
        git(self.home, "clone", "--quiet", self.main, self.workspace)
        members = []
        self.reviewed_commits = []
        sources = ((self.lane, "3", "step-1", "first"),
                   (self.other, "4", "step-2", "second"))
        for repo, lane, branch, name in sources:
            git(repo, "checkout", "--quiet", "-b", branch, old_base)
            if lane == "3":
                write(os.path.join(repo, review_verdict.GRANT_TABLE),
                      "not a review-bar table\n")
                git(repo, "add", review_verdict.GRANT_TABLE)
            tip = commit(repo, "1.2: independent change", name=name)
            self.reviewed_commits.append(tip)
            for role in ("dcfs-reviewer", "dcfs-style-reviewer"):
                out, err = io.StringIO(), io.StringIO()
                code = review_verdict.main(
                    ["record", "--repo", repo, "--commit", tip, "--model",
                     "fixture-reviewer", "--role", role, "--verdict", "MERGE",
                     "--round", "1"],
                    environ={"DCFS_DASHBOARD_DIR": self.dashboard},
                    stdout=out, stderr=err)
                self.assertEqual(code, 0, err.getvalue())
            # The review names an object absent from the fetched branch.
            reviewed = tip
            git(repo, "rebase", "--quiet", "--onto", self.base, old_base)
            tip = git(repo, "rev-parse", "HEAD")
            for entry in review_verdict.rebased_entries(
                    repo, self.dashboard, tip, reviewed, self.base,
                    premerge.utc_now()):
                review_verdict.write_entry(self.dashboard, entry)
            members.append({"lane": lane, "branch": branch, "tip": tip})
        git(self.workspace, "checkout", "--quiet", "-b", "batch")
        parent = self.base
        for member, repo in zip(members, (self.lane, self.other)):
            git(self.workspace, "fetch", "--quiet", repo, member["branch"])
            git(self.workspace, "cherry-pick", "--quiet", member["tip"])
            integrated = git(self.workspace, "rev-parse", "HEAD")
            member.update(parent=parent, integrated=integrated)
            if git(self.workspace, "rev-parse", integrated + "^{tree}") != git(
                    self.workspace, "rev-parse", member["tip"] + "^{tree}"):
                for role in ("dcfs-reviewer", "dcfs-style-reviewer"):
                    code = review_verdict.main(
                        ["record", "--repo", self.workspace, "--commit",
                         integrated, "--model", "fixture-reviewer", "--role",
                         role, "--verdict", "MERGE", "--round", "1"],
                        environ={"DCFS_DASHBOARD_DIR": self.dashboard},
                        stdout=io.StringIO(), stderr=io.StringIO())
                    self.assertEqual(code, 0)
            parent = integrated
        self.batch = {"base": self.base, "members": members}
        self.tip = parent
        self.tree = git(self.workspace, "rev-parse", "HEAD^{tree}")
        premerge.write_record(self.dashboard, {
            "tree": self.tree, "result": "pass", "marker": True,
            "listed": 1, "executed": 1,
            "tests": {"small": {"executed": 1, "cached": 0}}})

    def merge(self, graph=None):
        return merge_lane.merge_lane(self.env, "3", "batch", graph=graph,
                                     batch=self.batch,
                                     batch_repo=self.workspace)

    def test_both_reviewed_ranges_land_as_one_exact_fast_forward(self):
        self.assertEqual(merge_lane.check_lane(
            self.env, "3", "batch", batch=self.batch,
            batch_repo=self.workspace), [])
        self.merge()
        self.assertEqual(git(self.main, "rev-parse", "HEAD"), self.tip)
        for repo, member in zip((self.lane, self.other), self.batch["members"]):
            self.assertEqual(git(repo, "rev-parse", "HEAD"), member["tip"])

    def test_member_review_bar_comes_from_main_not_integration_parent(self):
        parent = self.batch["members"][1]["parent"]
        self.assertEqual(git(self.workspace, "show", parent + ":"
                             + review_verdict.GRANT_TABLE),
                         "not a review-bar table")
        self.merge()
        self.assertEqual(git(self.main, "rev-parse", "HEAD"), self.tip)

    def test_source_only_review_objects_remain_visible_for_every_member(self):
        for repo, reviewed in zip((self.lane, self.other),
                                  self.reviewed_commits):
            self.assertEqual(git(repo, "cat-file", "-t", reviewed), "commit")
        self.merge()
        self.assertEqual(git(self.main, "rev-parse", "HEAD"), self.tip)

    def test_missing_second_member_review_refuses_without_moving_main(self):
        # No record of the member's tip tree (the integrated tree is the same
        # one) nor of the tree the reviewers read before the rebase: the
        # delta was never reviewed anywhere. With the pre-rebase records left
        # the same delta on another base stands by the F738 mechanical carry,
        # which judges on main's tables, not on the parent's
        # (docs/rules/process/one-review-bar.md).
        for rev in ("HEAD", self.reviewed_commits[1]):
            tree = git(self.other, "rev-parse", rev + "^{tree}")
            shutil.rmtree(review_verdict.record_dir(self.dashboard, tree),
                          ignore_errors=True)
        with self.assertRaisesRegex(merge_lane.Refusal, "no review verdict"):
            self.merge()
        self.assertEqual(git(self.main, "rev-parse", "HEAD"), self.base)

    def test_red_target_reached_only_by_second_member_still_blocks(self):
        merge_lane.mark_red(self.env, "//pkg:broken", "author", "F9")
        graph = merge_lane.TestGraph({"//:second": {"//pkg:broken"}},
                                     {"//pkg:broken"})
        with self.assertRaisesRegex(merge_lane.Refusal, "//pkg:broken"):
            self.merge(graph)
        self.assertEqual(git(self.main, "rev-parse", "HEAD"), self.base)

    def test_pass_for_an_intermediate_tree_is_not_combined_evidence(self):
        os.unlink(premerge.record_path(self.dashboard, self.tree))
        with self.assertRaisesRegex(merge_lane.Refusal, "pre-merge record"):
            self.merge()
        self.assertEqual(git(self.main, "rev-parse", "HEAD"), self.base)

    def test_unreviewed_extra_commit_cannot_hide_in_a_member_range(self):
        tip = commit(self.workspace, "1.3: hidden change", name="hidden")
        self.batch["members"][-1]["integrated"] = tip
        with self.assertRaisesRegex(merge_lane.Refusal, "patch-id"):
            self.merge()
        self.assertEqual(git(self.main, "rev-parse", "HEAD"), self.base)

    def test_a_renamed_member_branch_is_drift_not_a_defect(self):
        # formal/merge_queue.tla: Invalidate (the source moved), never Reject.
        git(self.other, "branch", "-m", "step-2", "renamed")
        with self.assertRaises(merge_lane.MemberDrift):
            self.merge()
        reasons = merge_lane.check_lane(
            self.env, "3", "batch", batch=self.batch,
            batch_repo=self.workspace)
        self.assertEqual(reasons.status(), merge_lane.DRIFT_STATUS)
        self.assertEqual(git(self.main, "rev-parse", "HEAD"), self.base)

    def test_a_missing_batch_branch_in_the_repo_is_drift(self):
        reasons = merge_lane.check_lane(
            self.env, "3", "gone", batch=self.batch,
            batch_repo=self.workspace)
        self.assertEqual(reasons.status(), merge_lane.DRIFT_STATUS)

    def test_changed_base_or_dirty_member_refuses_before_main_moves(self):
        self.batch["base"] = "wrong-base"
        with self.assertRaisesRegex(merge_lane.Refusal, "tested base"):
            self.merge()
        self.batch["base"] = self.base
        write(os.path.join(self.other, "second"), "uncommitted edit\n")
        with self.assertRaisesRegex(merge_lane.MemberDrift, "not clean"):
            self.merge()
        self.assertEqual(git(self.main, "rev-parse", "HEAD"), self.base)

    def test_member_snapshot_requires_commit_ids_not_mutable_symbolic_refs(
            self):
        for value in ("HEAD", None, ""):
            with self.subTest(value=value):
                self.batch["members"][-1]["integrated"] = value
                with self.assertRaisesRegex(merge_lane.Refusal,
                                             "invalid batch member chain"):
                    self.merge()
                self.assertEqual(git(self.main, "rev-parse", "HEAD"), self.base)


class ReviewGateTest(lane_fixture.LaneFixture):
    """A merge needs a passing review verdict for the tree it lands
    (review_verdict.judge), however merge_lane is run: land checks it too,
    but a direct merge_lane run must not skip it."""

    def setUp(self):
        super().setUp()
        patch = mock.patch.object(merge_lane, "check_premerge")
        patch.start()
        self.addCleanup(patch.stop)
        git(self.lane, "checkout", "-q", "-b", "step-1")
        self.tip = commit(self.lane, "1.2: lane work")

    def review(self, *argv):
        out, err = io.StringIO(), io.StringIO()
        code = review_verdict.main(
            ["record", "--repo", self.lane, *argv],
            environ={"DCFS_DASHBOARD_DIR": self.dashboard},
            stdout=out, stderr=err)
        self.assertEqual(code, 0, err.getvalue())

    def review_both(self, rev):
        for role in ("dcfs-reviewer", "dcfs-style-reviewer"):
            self.review("--commit", rev, "--model", "claude-opus-5-5",
                        "--role", role, "--verdict", "MERGE", "--round", "1")

    def merge(self):
        return merge_lane.merge_lane(self.env, "3", "step-1")

    def head(self):
        return git(self.main, "rev-parse", "HEAD")

    def test_a_merge_without_a_review_verdict_is_refused(self):
        before = self.head()

        with self.assertRaises(merge_lane.Refusal) as caught:
            self.merge()

        self.assertIn("no review verdict is recorded for tree", str(
            caught.exception))
        self.assertIn("docs/rules/process/step-review.md", str(
            caught.exception))
        self.assertEqual(self.head(), before)

    def test_a_check_reports_a_missing_review_verdict(self):
        reasons = merge_lane.check_lane(self.env, "3", "step-1")

        self.assertTrue(any("no review verdict" in reason
                            for reason in reasons), reasons)

    def test_a_fix_verdict_is_refused(self):
        self.review_both(self.tip)
        self.review("--commit", self.tip, "--model", "claude-opus-5-5",
                    "--role", "dcfs-reviewer", "--verdict", "FIX",
                    "--round", "2")

        with self.assertRaisesRegex(merge_lane.Refusal, "is FIX"):
            self.merge()

    def test_a_reviewed_branch_merges(self):
        self.review_both(self.tip)

        self.merge()

        self.assertEqual(self.head(), self.tip)

    def test_a_rebased_verdict_is_judged_with_the_lanes_commits(self):
        # The reviewed commit is in the lane only: a rebase left it out of
        # the branch that main fetches.
        self.review_both(self.tip)
        commit(self.main, "1.3: main moves", name="other")
        git(self.lane, "fetch", "-q", "origin", "main")
        git(self.lane, "rebase", "-q", "origin/main")
        rebased = git(self.lane, "rev-parse", "HEAD")
        self.review("--main", "origin/main", "--commit", rebased,
                    "--rebased-from", self.tip)

        self.merge()

        self.assertEqual(self.head(), rebased)

    def test_review_verdict_is_a_gate_source(self):
        self.assertEqual(merge_lane.gate_sources()["review_verdict.py"],
                         review_verdict.__file__)


class GateSourceTest(lane_fixture.LaneFixture):
    """`--check` and a merge run main's merge_lane.py, premerge.py and
    review_verdict.py, never a branch's, so a branch cannot delete or loosen
    its own gate. The running files are the ones the modules were loaded from
    (`__file__`); main has them in tools/agents/ at refs/heads/main."""

    def setUp(self):
        super().setUp()
        for gate in ("check_premerge", "check_review"):
            patch = mock.patch.object(merge_lane, gate)
            patch.start()
            self.addCleanup(patch.stop)
        os.makedirs(os.path.join(self.main, "tools/agents"))
        for module in (merge_lane, premerge, review_verdict):
            shutil.copyfile(module.__file__, os.path.join(
                self.main, "tools/agents", os.path.basename(module.__file__)))
        git(self.main, "add", "tools")
        git(self.main, "commit", "-q", "-m", "1.1: the gate's sources")
        git(self.lane, "fetch", "-q", "origin", "main")
        git(self.lane, "checkout", "-q", "-b", "step-F2", "origin/main")
        self.tip = commit(self.lane, "1.2: lane work")

    def run_main(self, argv):
        out, err = io.StringIO(), io.StringIO()
        status = merge_lane.main(argv, env=self.env, stdout=out, stderr=err)
        return status, out.getvalue(), err.getvalue()

    def merge(self):
        return self.run_main(["--lane", "3", "--branch", "step-F2"])

    def check(self):
        return self.run_main(
            ["--check", "--lane", "3", "--branch", "step-F2"])

    def head(self):
        return git(self.main, "rev-parse", "HEAD")

    def edited(self, module):
        """Runs `module` from a copy that differs from main's, as a branch that
        changed it has."""
        path = os.path.join(self.home, "branch",
                            os.path.basename(module.__file__))
        with open(module.__file__, encoding="utf-8") as f:
            write(path, f.read() + "# the branch's edit\n")
        patch = mock.patch.object(module, "__file__", path)
        patch.start()
        self.addCleanup(patch.stop)

    def assertRefusedNamingTheRule(self, status, out, err, *parts):
        self.assertEqual((status, out),
                         (merge_lane.NO_ANSWER_STATUS, ""))
        for part in ("F218", merge_lane.MERGE_RULE,
                     "land runs it from the gate checkout `<lane>.gate`",
                     "rebase the branch onto the new origin/main and run "
                     "land again", *parts):
            self.assertIn(part, err)

    def test_a_merge_with_a_merge_lane_that_is_not_mains_is_refused(self):
        before = self.head()
        self.edited(merge_lane)

        status, out, err = self.merge()

        self.assertRefusedNamingTheRule(status, out, err, "merge_lane.py")
        self.assertEqual(self.head(), before)

    def test_a_check_with_a_merge_lane_that_is_not_mains_is_refused(self):
        self.edited(merge_lane)

        status, out, err = self.check()

        self.assertRefusedNamingTheRule(status, out, err, "merge_lane.py")

    def test_a_premerge_that_is_not_mains_is_refused(self):
        before = self.head()
        self.edited(premerge)

        status, out, err = self.merge()

        self.assertRefusedNamingTheRule(status, out, err, "premerge.py")
        self.assertEqual(self.head(), before)

    def test_a_review_verdict_that_is_not_mains_is_refused(self):
        before = self.head()
        self.edited(review_verdict)

        status, out, err = self.merge()

        self.assertRefusedNamingTheRule(status, out, err, "review_verdict.py")
        self.assertEqual(self.head(), before)

    def test_sources_that_are_mains_merge_as_before(self):
        status, out, err = self.merge()

        self.assertEqual((status, err), (0, ""))
        self.assertEqual(self.head(), self.tip)

    def test_sources_that_are_mains_check_as_before(self):
        status, out, err = self.check()

        self.assertEqual((status, err), (0, ""))
        self.assertIn("ok:", out)

    def test_the_red_record_commands_run_from_any_source(self):
        """A guard: they read and write the record only, no gate."""
        self.edited(merge_lane)

        self.assertEqual(self.run_main(
            ["--mark-red", "//tools:a_test", "--owner", "russ",
             "--step", "F9"])[0], 0)
        status, out, err = self.run_main(["--list-red"])
        self.assertEqual((status, err), (0, ""))
        self.assertIn("//tools:a_test", out)
        self.assertEqual(self.run_main(
            ["--clear-red", "//tools:a_test"])[0], 0)

    def test_a_main_without_the_source_is_no_answer(self):
        git(self.main, "rm", "-q", "tools/agents/premerge.py")
        git(self.main, "commit", "-q", "-m", "1.1: drop premerge")
        git(self.lane, "fetch", "-q", "origin", "main")
        git(self.lane, "rebase", "-q", "origin/main")
        before = self.head()

        status, out, err = self.merge()

        self.assertRefusedNamingTheRule(status, out, err, "premerge.py")
        self.assertIn("cannot tell", err)
        self.assertEqual(self.head(), before)

    def test_a_running_source_that_cannot_be_read_is_no_answer(self):
        before = self.head()
        patch = mock.patch.object(
            merge_lane, "__file__", os.path.join(self.home, "gone.py"))
        patch.start()
        self.addCleanup(patch.stop)

        status, out, err = self.merge()

        self.assertRefusedNamingTheRule(status, out, err, "merge_lane.py")
        self.assertIn("cannot tell", err)
        self.assertIn("gone.py", err)
        self.assertEqual(self.head(), before)

    def test_a_missing_main_ref_is_no_answer(self):
        git(self.main, "branch", "-m", "trunk")

        status, out, err = self.check()

        self.assertRefusedNamingTheRule(status, out, err)
        self.assertIn("cannot tell", err)


if __name__ == "__main__":
    unittest.main()
