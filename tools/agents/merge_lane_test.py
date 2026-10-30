# SPDX-License-Identifier: MIT
"""Tests for merge_lane, run against fake repositories (lane_fixture)."""

import io
import json
import os
import re
import shlex
import shutil
import subprocess
import sys
import unittest
from unittest import mock

import lane_fixture
from lane_fixture import commit, git, write
import merge_lane
import premerge


# The file merge_lane appends the events of formal/MergeBoundTrace.tla to; not
# DCFS_MERGE_TRACE, which is MergeTrace.tla's.
TRACE_ENV = "DCFS_MERGEBOUND_TRACE"
# The file the evidence check appends its events to, and the rule its refusals
# name (premerge.TRACE_ENV; docs/rules/process/fail-no-answer.md).
EVIDENCE_TRACE_ENV = "DCFS_EVIDENCE_TRACE"
FAIL_NO_ANSWER = "docs/rules/process/fail-no-answer.md"
# The version of the diff-coverage part of the record that this reads
# (COVERAGE_VERSION), and the C++ it covers (premerge.is_code).
COVERAGE_VERSION = 1
CODE_PREFIXES = ("dcfs/", "bench/", "tools/")
# The manual record of a large-tier pass: one JSON line per pass
# (merge_lane.MANUAL_PASSES). The file of the older format, large_tier_manual.
# txt (a commit per line, no counts), is not read.
MANUAL = "large_tier_manual.jsonl"
OLD_MANUAL = "large_tier_manual.txt"
TESTDATA = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                        "testdata")


def trace_for(test_id):
    """The tracer of a test when the run records traces for the model
    (DCFS_MERGE_TRACE_DIR, formal/MergeTrace.tla); else None."""
    directory = os.environ.get("DCFS_MERGE_TRACE_DIR")
    if not directory:
        return None
    return merge_lane.file_tracer(os.path.join(directory, test_id + ".jsonl"))


def fake_gh(jobs_by_run):
    """A runner for `gh run view RUN --json jobs`: the jobs of each run."""
    def runner(cmd, **kwargs):
        if cmd[:3] != ["gh", "run", "view"] or cmd[4:] != ["--json", "jobs"]:
            raise AssertionError("unexpected command: %r" % cmd)
        if cmd[3] not in jobs_by_run:
            return subprocess.CompletedProcess(cmd, 1, "", "no such run")
        return subprocess.CompletedProcess(
            cmd, 0, json.dumps({"jobs": jobs_by_run[cmd[3]]}), "")
    return runner


def pass_line(commit, **changes):
    """One line of the manual record: a pass of 2 large and 1 enormous test,
    one of them from the cache, at `commit`, as the evidence check reads it
    (large_tier.problem). `changes` replace fields."""
    record = {
        "commit": commit, "date": "2026-10-30T12:00:00Z", "marker": True,
        "listed": 3, "executed": 3, "unmatched": 0, "shard": "0/1",
        "sizes": ["large", "enormous"],
        "tests": {"large": {"executed": 1, "cached": 1},
                  "enormous": {"executed": 1, "cached": 0}}}
    record.update(changes)
    return json.dumps(record, sort_keys=True) + "\n"


def write_pass(dashboard, commit, **changes):
    """Appends a valid pass at `commit` to the manual record."""
    path = os.path.join(dashboard, MANUAL)
    os.makedirs(dashboard, exist_ok=True)
    with open(path, "a", encoding="utf-8") as f:
        f.write(pass_line(commit, **changes))


def full_jobs(conclusion):
    """The jobs of a CI run whose `full` shards ended with `conclusion`."""
    jobs = [{"name": "fast", "conclusion": "success"}]
    if conclusion:
        jobs += [{"name": "full (%d)" % k, "conclusion": conclusion}
                 for k in range(3)]
    return jobs


class MergeFixture(lane_fixture.LaneFixture):
    """A lane whose merges need no pre-merge record, so that the tests of the
    other gates need not write one (PremergeTest is the one that does)."""

    def setUp(self):
        super().setUp()
        patch = mock.patch.object(merge_lane, "check_premerge")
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

    def test_the_bound_on_unverified_merges_is_the_one_the_model_gives(self):
        # A deliberate second copy of N: formal/README-mergebound.md ("The
        # value of N") derives 16, so changing the constant means changing it.
        self.assertEqual(merge_lane.MAX_UNVERIFIED, 16)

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

    def test_a_docs_only_change_lands_while_its_reader_is_red(self):
        self.mark("//docs:plan_test")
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

        self.assertEqual(status, 1)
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

        self.assertEqual((status, out), (1, ""))
        self.assertIn("//tools:a_test", err)


class MergeTraceTest(MergeFixture):
    """The lines merge_lane writes for formal/MergeTrace.tla."""

    def setUp(self):
        super().setUp()
        write(os.path.join(self.main, "tools/BUILD.bazel"), "# build\n")
        git(self.main, "add", "tools")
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
        commit(self.lane, "1.2: plan", name="docs/plan.md")

        merge_lane.merge_lane(self.env, "3", "step-F2", trace=self.lines.append)

        self.assertEqual(self.lines, [
            {"s": "F2", "ev": "land", "affects": [], "global": False,
             "docs": True}])

    def test_a_file_tracer_appends_json_lines(self):
        path = os.path.join(self.home, "trace.jsonl")
        trace = merge_lane.file_tracer(path)

        trace({"s": "F2", "ev": "mark", "t": "//a:b"})
        trace({"s": "F2", "ev": "clear", "t": "//a:b"})

        with open(path, encoding="utf-8") as f:
            self.assertEqual(
                [json.loads(line)["ev"] for line in f], ["mark", "clear"])


class BoundFixture(MergeFixture):
    """Merges at a bound of 2 unverified code merges."""

    def setUp(self):
        super().setUp()
        patch = mock.patch.object(merge_lane, "MAX_UNVERIFIED", 2)
        patch.start()
        self.addCleanup(patch.stop)
        self.step = 0
        self.jobs = {"7": full_jobs("success")}
        self.env.runner = fake_gh(self.jobs)

    def stage(self, name):
        """Commits `name` in the lane on main; returns the branch."""
        self.step += 1
        branch = "step-%d" % self.step
        git(self.lane, "fetch", "-q", self.main, "main")
        git(self.lane, "checkout", "-q", "-B", branch, "FETCH_HEAD")
        commit(self.lane, "1.2: work", name=name)
        return branch

    def land(self, name):
        merge_lane.merge_lane(self.env, "3", self.stage(name))
        return git(self.main, "rev-parse", "HEAD")

    def record_ci(self, sha, workflow="CI", result="success",
                  trigger="push", full="success"):
        self.jobs["7"] = full_jobs(full)
        write(os.path.join(self.dashboard, "ci.json"), json.dumps([{
            "run": "7", "workflow": workflow, "commit": sha[:8],
            "result": result, "trigger": trigger,
            "started": "2026-10-27T00:00:00Z"}]))

    def refused(self, name):
        branch = self.stage(name)
        before = git(self.main, "rev-parse", "HEAD")
        with self.assertRaises(merge_lane.Refusal) as caught:
            merge_lane.merge_lane(self.env, "3", branch)
        self.assertEqual(git(self.main, "rev-parse", "HEAD"), before)
        return str(caught.exception)


class BoundTest(BoundFixture):
    """The bound on unverified code merges (formal/README-mergebound.md)."""

    def test_refuses_a_code_merge_at_the_bound_naming_what_clears_it(self):
        self.land("a")
        self.land("b")

        message = self.refused("c")

        self.assertIn("2 code merges", message)
        self.assertIn("limit 2", message)
        self.assertIn("large tier", message)
        self.assertIn(MANUAL, message)

    def test_the_refusal_gives_the_foremans_unblock_procedure(self):
        self.land("a")
        self.land("b")

        message = self.refused("c")

        for text in ("the merging foreman runs the large tier locally at "
                     "main's tip", "worktree of main", "one guest at a time",
                     "uncached", "--local_test_jobs=1",
                     "--cache_test_results=no", "Only if it passes, record",
                     "--record-large-tier LOG --worktree WORKTREE",
                     "If it is red, record "
                     "nothing", "--mark-red TARGET --owner OWNER --step STEP",
                     "at most 4 large runs"):
            self.assertIn(text, message)

    def test_the_printed_large_tier_command_selects_large_tests(self):
        # .github/ci/test.sh applies --sizes only on the --shard path
        # (its "Sharding" header), and --config=fast adds
        # --test_size_filters=small (.bazelrc, `test:fast`): the first
        # command the refusal printed ran 578 small tests and no large one
        # (docs/plan/notes/test-regime-2026-10-29.md, "Why").
        self.land("a")
        self.land("b")

        message = self.refused("c")

        printed = re.findall(r"`(DCFS_CI_KVM=1 \.github/ci/test\.sh [^`]*)`",
                             message)
        self.assertEqual(len(printed), 1, message)
        # DCFS_CI_KVM=1: without it test.sh leaves out six pjdfstest xfs and
        # btrfs tests, and a local pass would be of 52 of the 58 targets.
        self.assertEqual(
            shlex.split(printed[0]),
            ["DCFS_CI_KVM=1", ".github/ci/test.sh", "--sizes=large,enormous",
             "--shard=0/1", "--local_test_jobs=1", "--cache_test_results=no"])

    def test_the_manual_record_of_a_worktrees_commit_clears_the_count(self):
        self.land("a")
        self.land("b")
        self.refused("c")
        # The procedure of the refusal: a worktree of main at its tip, and
        # its commit appended to the manual record.
        tree = os.path.join(self.home, "large-tier")
        git(self.main, "worktree", "add", "-q", "--detach", tree, "main")
        write_pass(self.dashboard, git(tree, "rev-parse", "HEAD"))

        self.land("c")
        self.land("d")
        self.assertIn("2 code merges", self.refused("e"))

    def test_a_doc_only_merge_is_not_counted_and_not_refused(self):
        self.land("a")
        self.land("docs/note.md")
        self.land("README.md")
        self.land("b")

        self.assertIn("2 code merges", self.refused("c"))
        self.land("docs/more.md")

    def test_a_merge_of_code_and_docs_is_a_code_merge(self):
        branch = self.stage("docs/x.md")
        commit(self.lane, "1.2: code", name="code")
        merge_lane.merge_lane(self.env, "3", branch)
        self.land("b")

        self.assertIn("2 code merges", self.refused("c"))

    def test_a_ci_pass_at_a_main_commit_clears_the_merges_up_to_it(self):
        first = self.land("a")
        self.land("b")
        self.record_ci(first)

        self.land("c")

        self.assertIn("2 code merges", self.refused("d"))

    def test_a_pass_stays_after_ci_json_no_longer_shows_it(self):
        self.land("a")
        self.record_ci(self.land("b"))
        self.land("c")
        write(os.path.join(self.dashboard, "ci.json"), "[]")

        self.land("d")

        self.assertIn("2 code merges", self.refused("e"))

    def test_a_ci_pass_at_main_head_clears_every_merge(self):
        self.land("a")
        self.record_ci(self.land("b"))

        self.land("c")
        self.land("d")

    def test_only_a_successful_push_run_of_ci_is_a_pass(self):
        self.land("a")
        head = self.land("b")
        for kwargs in ({"result": "skipped"}, {"result": "failure"},
                       {"result": "in_progress"}, {"workflow": "Mutation"},
                       {"trigger": "pull_request"},
                       {"full": "skipped"}, {"full": "failure"},
                       {"full": None}):
            self.record_ci(head, **kwargs)
            self.assertIn("2 code merges", self.refused("x"), kwargs)

    def test_a_run_gh_cannot_show_is_no_pass(self):
        self.land("a")
        head = self.land("b")
        self.record_ci(head)
        self.jobs.clear()

        self.assertIn("2 code merges", self.refused("c"))

    def test_a_missing_gh_is_no_pass(self):
        self.land("a")
        head = self.land("b")
        self.record_ci(head)

        def no_gh(cmd, **kwargs):
            raise FileNotFoundError(cmd[0])

        self.env.runner = no_gh

        self.assertIn("2 code merges", self.refused("c"))

    def test_a_malformed_record_line_is_skipped(self):
        write(os.path.join(self.dashboard, "large_tier_merges.jsonl"),
              "not json\n")
        self.land("a")
        self.land("b")

        self.assertIn("2 code merges", self.refused("c"))

    def test_a_record_line_that_is_no_object_is_skipped(self):
        write(os.path.join(self.dashboard, "large_tier_merges.jsonl"),
              "5\nnull\n[1]\n\"x\"\n")
        self.land("a")
        self.land("b")

        self.assertIn("2 code merges", self.refused("c"))

    def test_gh_output_that_is_no_job_list_is_no_pass(self):
        self.land("a")
        head = self.land("b")
        self.record_ci(head)
        for stdout in ("null", "[1]", '{"jobs": null}', '{"jobs": [3]}',
                       '{"jobs": {}}', "not json"):
            self.env.runner = lambda cmd, out=stdout, **kwargs: (
                subprocess.CompletedProcess(cmd, 0, out, ""))
            self.assertIn("2 code merges", self.refused("x"), stdout)

    def test_the_newest_of_several_passes_covers_the_most(self):
        first = self.land("a")
        self.land("docs/n.md")
        second = self.land("b")
        for commit_ in (second, first, second):
            write_pass(self.dashboard, commit_)

        self.land("c")
        self.land("d")
        self.assertIn("2 code merges", self.refused("e"))

    def test_a_malformed_or_unknown_manual_pass_is_ignored(self):
        self.land("a")
        self.land("b")
        write(os.path.join(self.dashboard, MANUAL), "not-a-sha\n")
        write_pass(self.dashboard, "0123abcd" * 5)

        self.assertIn("2 code merges", self.refused("c"))

    def test_a_ci_pass_at_a_commit_main_does_not_have_is_ignored(self):
        self.land("a")
        self.land("b")
        self.record_ci("deadbeef" * 5)

        self.assertIn("2 code merges", self.refused("c"))

    def test_a_manual_run_recorded_at_main_head_is_a_pass(self):
        self.land("a")
        head = self.land("b")
        write_pass(self.dashboard, head)

        self.land("c")

    def test_a_refused_merge_is_not_counted(self):
        self.land("a")
        self.land("b")
        self.refused("c")
        self.refused("d")

        record = os.path.join(self.dashboard, "large_tier_merges.jsonl")
        with open(record, encoding="utf-8") as f:
            self.assertEqual(len(f.read().splitlines()), 2)

    def test_a_merge_repo_shape_rolls_back_is_not_counted(self):
        self.land("a")
        branch = self.stage("SHAPE_BROKEN")
        with self.assertRaises(merge_lane.Refusal):
            merge_lane.merge_lane(self.env, "3", branch)

        self.land("b")

    def test_a_check_reports_the_bound_and_changes_nothing(self):
        self.land("a")
        head = self.land("b")
        self.record_ci(head)
        branch = self.stage("c")
        before = os.listdir(self.dashboard)

        self.assertEqual(merge_lane.check_lane(self.env, "3", branch), [])
        self.assertEqual(sorted(os.listdir(self.dashboard)),
                         sorted(before))
        self.assertNotIn("large_tier_passes.txt", os.listdir(self.dashboard))

        write(os.path.join(self.dashboard, "ci.json"), "[]")
        reasons = merge_lane.check_lane(self.env, "3", branch)
        self.assertEqual(len(reasons), 1)
        self.assertIn("2 code merges", reasons[0])

    def test_main_exits_1_and_names_the_refusal(self):
        self.land("a")
        self.land("b")
        branch = self.stage("c")
        out, err = io.StringIO(), io.StringIO()

        status = merge_lane.main(
            ["--lane", "3", "--branch", branch], env=self.env,
            stdout=out, stderr=err)

        self.assertEqual((status, out.getvalue()), (1, ""))
        self.assertIn("2 code merges", err.getvalue())

    def test_a_trace_is_written_when_asked(self):
        trace = os.path.join(self.home, "trace")
        self.env.environ[TRACE_ENV] = trace
        self.land("a")
        self.land("docs/x.md")
        self.land("b")
        self.refused("c")

        with open(trace, encoding="utf-8") as f:
            events = [json.loads(line) for line in f]
        self.assertEqual(
            [(e["ev"], e["unverified"]) for e in events],
            [("merge_code", 0), ("merge_doc", 1), ("merge_code", 1),
             ("refuse", 2)])
        self.assertEqual({e["n"] for e in events}, {2})


def fixture_log(name):
    with open(os.path.join(TESTDATA, name), encoding="utf-8") as f:
        return f.read()


def whole_run_log():
    """The cached-shard fixture as the log of the run of the whole large tier:
    the fixture is shard 1/3 of CI's `full` job, and its header is the only
    line that says so. A record is of the whole tier, `--shard=0/1`
    (large_tier.problem, `partial`)."""
    text = fixture_log("large_tier_cached_shard.log")
    assert text.startswith("test.sh: shard 1/3 of sizes large,enormous: 19 ")
    return text.replace("shard 1/3", "shard 0/1", 1)


class LargeTierRecordTest(BoundFixture):
    """The record of a large-tier pass is evidence, and a check of evidence
    that ran on nothing is no answer (docs/rules/process/fail-no-answer.md).

    `merge_lane --record-large-tier LOG --worktree WORKTREE` reads the log of
    the run of test.sh --sizes=large,enormous --shard=0/1 (the lines `test.sh:
    listed SIZE LABEL`, Bazel's lines `LABEL [(cached)] PASSED` and its
    summary) and records the pass at the worktree's commit with the counts
    per size, or refuses and records nothing.

    The logs (testdata/):
      large_tier_small_only.log   the run of 2026-10-28 that was recorded as
                                  a pass: 578 small tests, no large one
                                  (lane-14/.review/large-tier2/run.log with
                                  the progress and compiler lines removed:
                                  the first four lines, the INFO lines of
                                  the analysis and the build, every result
                                  line and the summary).
      large_tier_cached_shard.log shard 1/3 of CI's `full` job at run
                                  39533899060: 19 targets, every result from
                                  the cache, "Executed 0 out of 19" (the
                                  timestamps removed). It has the `test.sh:
                                  listed` lines that test.sh writes now, with
                                  the sizes `bazel query` gives the 19 labels
                                  at this tree, 15 large and 4 enormous.
    """

    def setUp(self):
        super().setUp()
        self.land("a")
        self.land("b")
        self.tree = os.path.join(self.home, "large-tier")
        git(self.main, "worktree", "add", "-q", "--detach", self.tree, "main")
        self.tip = git(self.tree, "rev-parse", "HEAD")

    def run_main(self, *argv):
        """merge_lane.main over argv; returns (exit status, stdout, stderr)."""
        out, err = io.StringIO(), io.StringIO()
        try:
            status = merge_lane.main(list(argv), env=self.env, stdout=out,
                                     stderr=err)
        except SystemExit as exit_:  # argparse: an option it does not know
            status = exit_.code
        return status, out.getvalue(), err.getvalue()

    def record(self, text, worktree=None):
        """Runs --record-large-tier over a log with `text`; returns (exit
        status, stdout, stderr)."""
        log = os.path.join(self.home, "large-tier.log")
        write(log, text)
        return self.run_main("--record-large-tier", log, "--worktree",
                             worktree or self.tree)

    def recorded(self):
        path = os.path.join(self.dashboard, MANUAL)
        if not os.path.exists(path):
            return []
        with open(path, encoding="utf-8") as f:
            return [json.loads(line) for line in f if line.strip()]

    def refused_record(self, text, shape):
        status, out, err = self.record(text)
        self.assertEqual((status, out), (1, ""), err)
        self.assertIn("shape `%s`" % shape, err)
        self.assertIn(FAIL_NO_ANSWER, err)
        self.assertEqual(self.recorded(), [])
        self.assertIn("2 code merges", self.refused("c"))

    def test_the_small_only_run_that_was_recorded_is_refused(self):
        # 578 results, none of them a large test, and a listing of nothing.
        self.refused_record(fixture_log("large_tier_small_only.log"), "empty")

    def test_a_listing_of_small_tests_only_has_no_large_result(self):
        text = whole_run_log().replace(
            "listed enormous", "listed medium").replace(
            "listed large", "listed small")

        self.refused_record(text, "no_large_result")

    def test_a_log_without_the_summary_has_no_completion_marker(self):
        text = whole_run_log()
        killed = text[:text.index("\nExecuted ")]

        self.refused_record(killed, "no_marker")

    def test_a_failed_test_is_no_pass(self):
        text = whole_run_log()
        failed = re.sub(r"(?m)^(//test/qemu:nfs_test +)\(cached\) PASSED",
                        r"\1FAILED", text).replace(
            "Executed 0 out of 19 tests: 19 tests pass.",
            "Executed 1 out of 19 tests: 18 tests pass and 1 fails locally.")

        self.assertNotEqual(failed, text)
        self.refused_record(failed, "no_marker")

    def test_a_listed_target_without_a_result_is_a_count_mismatch(self):
        lines = whole_run_log().splitlines(True)
        text = "".join(line for line in lines
                       if not line.startswith("//test/qemu:nfs_test "))

        self.refused_record(text, "count_mismatch")

    def test_a_result_that_was_not_listed_is_a_count_mismatch(self):
        text = whole_run_log().replace(
            "test.sh: listed large //test/qemu:nfs_test\n", "")

        self.refused_record(text, "count_mismatch")

    def test_a_shard_of_the_tier_is_refused_though_it_has_large_results(self):
        # CI's shard 1/3 as it is (header line 1): 19 results, every one a
        # large or enormous test, and two thirds of the tier not run. It must
        # not clear the count of the merges up to main's tip.
        self.refused_record(fixture_log("large_tier_cached_shard.log"),
                            "partial")

    def test_a_run_of_shard_0_of_3_is_refused(self):
        text = whole_run_log().replace("shard 0/1", "shard 0/3", 1)

        self.refused_record(text, "partial")

    def test_a_run_of_the_small_sizes_only_is_refused(self):
        text = whole_run_log().replace("of sizes large,enormous",
                                       "of sizes small,medium", 1)

        self.refused_record(text, "partial")

    def test_a_log_without_the_header_is_refused(self):
        text = whole_run_log().split("\n", 1)[1]

        self.refused_record(text, "partial")

    def test_a_worktree_at_a_commit_main_does_not_have_is_refused(self):
        # The gate would ignore the pass and keep refusing, with no word why.
        commit(self.tree, "1.2: not on main", name="elsewhere")

        status, out, err = self.record(whole_run_log())

        self.assertEqual((status, out), (1, ""), err)
        self.assertIn("not a commit of main", err)
        self.assertEqual(self.recorded(), [])

    def test_a_worktree_at_an_earlier_commit_of_main_is_recorded(self):
        # resolve_pass takes any commit at or before main's tip; main moves
        # on after the foreman's worktree was made.
        self.land("docs/x.md")

        status, _, err = self.record(whole_run_log())

        self.assertEqual((status, err), (0, ""))
        self.assertEqual([r["commit"] for r in self.recorded()], [self.tip])

    def test_a_fully_cached_run_is_nineteen_results_and_a_pass(self):
        # CI run 39533899060, shard 1: "Executed 0 out of 19 tests: 19 tests
        # pass." is 19 results, not none.
        status, out, err = self.record(
            whole_run_log())

        self.assertEqual((status, err), (0, ""))
        self.assertIn("19 listed, 19 results", out)
        [record] = self.recorded()
        self.assertRegex(record.pop("date"), r"^\d{4}-\d\d-\d\dT[\d:]+Z$")
        self.assertEqual(record, {
            "commit": self.tip, "marker": True, "listed": 19,
            "executed": 19, "unmatched": 0, "shard": "0/1",
            "sizes": ["large", "enormous"],
            "tests": {"large": {"executed": 0, "cached": 15},
                      "enormous": {"executed": 0, "cached": 4}}})
        self.land("c")

    def test_executed_and_cached_results_are_counted_per_size(self):
        text = whole_run_log()
        for label in ("//formal:large_test", "//test/qemu:nfs_test",
                      "//test/qemu:pjdfstest_rest_test_xfs"):
            text = re.sub(r"(?m)^(%s +)\(cached\) " % re.escape(label),
                          r"\1", text)
        text = text.replace("Executed 0 out of 19", "Executed 3 out of 19")

        status, _, err = self.record(text)

        self.assertEqual((status, err), (0, ""))
        [record] = self.recorded()
        self.assertEqual(record["tests"], {
            "large": {"executed": 2, "cached": 13},
            "enormous": {"executed": 1, "cached": 3}})
        self.assertEqual((record["listed"], record["executed"]), (19, 19))

    def test_a_dirty_worktree_is_refused(self):
        write(os.path.join(self.tree, "untracked"), "x\n")

        status, _, err = self.record(whole_run_log())

        self.assertEqual(status, 1)
        self.assertIn("not clean", err)
        self.assertEqual(self.recorded(), [])

    def test_a_worktree_that_is_no_checkout_is_refused(self):
        status, _, err = self.record(
            whole_run_log(),
            worktree=os.path.join(self.home, "nowhere"))

        self.assertEqual(status, 1)
        self.assertIn("nowhere", err)
        self.assertEqual(self.recorded(), [])

    def test_a_log_that_is_not_there_is_refused(self):
        status, out, err = self.run_main(
            "--record-large-tier", os.path.join(self.home, "no.log"),
            "--worktree", self.tree)

        self.assertEqual((status, out), (1, ""))
        self.assertIn("no.log", err)

    def test_a_record_without_a_worktree_is_a_usage_error(self):
        log = os.path.join(self.home, "large-tier.log")
        write(log, whole_run_log())

        status, out, err = self.run_main("--record-large-tier", log)

        self.assertEqual((status, out), (2, ""))
        self.assertEqual(self.recorded(), [])

    def test_a_record_that_is_no_answer_is_not_accepted_at_the_gate(self):
        # The file can be edited by hand: the gate checks what it reads.
        small = {"small": {"executed": 2, "cached": 1}}
        for changes, shape in (
                ({"listed": 0, "executed": 0, "tests": {}}, "empty"),
                ({"tests": small}, "no_large_result"),
                ({"executed": 2}, "count_mismatch"),
                ({"unmatched": 2}, "count_mismatch"),
                ({"marker": False}, "no_marker"),
                ({"marker": None}, "no_marker"),
                ({"tests": "unknown"}, "unparseable"),
                ({"listed": -1}, "unparseable"),
                ({"executed": True, "listed": True}, "unparseable"),
                ({"tests": {"large": {"executed": 5, "cached": 5}}},
                 "unparseable")):
            path = os.path.join(self.dashboard, MANUAL)
            if os.path.exists(path):
                os.unlink(path)
            write_pass(self.dashboard, self.tip, **changes)

            message = self.refused("c")

            self.assertIn("2 code merges", message, changes)
            self.assertIn("not accepted", message, changes)
            self.assertIn(self.tip[:8], message, changes)
            self.assertIn("shape `%s`" % shape, message, changes)
            self.assertIn(FAIL_NO_ANSWER, message, changes)

    def test_a_pass_without_counts_of_the_older_format_is_not_accepted(self):
        # A commit per line in large_tier_manual.txt, and a JSON line with
        # none of the counts: there are no valid ones of either kind.
        write(os.path.join(self.dashboard, OLD_MANUAL), self.tip + "\n")
        write(os.path.join(self.dashboard, MANUAL),
              json.dumps({"commit": self.tip}) + "\n" + self.tip + "\n")

        message = self.refused("c")

        self.assertIn("2 code merges", message)
        self.assertIn("shape `unparseable`", message)
        self.assertNotIn(OLD_MANUAL, message)

    def test_the_record_command_is_the_foremans_unblock_and_it_clears(self):
        status, _, err = self.record(
            whole_run_log())

        self.assertEqual((status, err), (0, ""))
        self.land("c")
        self.land("d")
        self.assertIn("2 code merges", self.refused("e"))


class BoundAtTheRealLimitTest(MergeFixture):
    """The limit as shipped (russ, 2026-10-27: 16): sixteen unverified code
    merges land and the seventeenth is refused."""

    def stage(self, name):
        git(self.lane, "fetch", "-q", self.main, "main")
        git(self.lane, "checkout", "-q", "-B", "step-" + name, "FETCH_HEAD")
        commit(self.lane, "1.2: work", name=name)
        return "step-" + name

    def test_sixteen_code_merges_land_and_the_seventeenth_is_refused(self):
        refused = []
        for k in range(16):
            try:
                merge_lane.merge_lane(self.env, "3", self.stage("code%d" % k))
            except merge_lane.Refusal:
                refused.append(k)
        self.assertEqual(refused, [])
        branch = self.stage("code16")

        with self.assertRaisesRegex(merge_lane.Refusal,
                                    "16 code merges.*limit 16"):
            merge_lane.merge_lane(self.env, "3", branch)


class TraceScenarioTest(MergeFixture):
    """The run //formal:merge_lane_trace records and TLC checks against
    formal/MergeBoundTrace.tla: with DCFS_MERGEBOUND_TRACE set, merge_lane
    writes the trace of these merges to that file; without it, to a file of
    the test. The scenario: three code merges, a doc merge, a refused code
    merge, a CI pass and the merge that now lands, a refusal, a manual pass
    and the merge that now lands."""

    def land(self, step, name):
        """Commits `name` on main in the lane and tries to merge it; returns
        the refusal's text, or None when the merge landed."""
        git(self.lane, "fetch", "-q", self.main, "main")
        git(self.lane, "checkout", "-q", "-B", step, "FETCH_HEAD")
        commit(self.lane, "1.2: work", name=name)
        return self.attempt(step)

    def attempt(self, step):
        try:
            merge_lane.merge_lane(self.env, "3", step)
        except merge_lane.Refusal as refusal:
            return str(refusal)
        return None

    def test_scenario(self):
        trace = os.environ.get(TRACE_ENV) or os.path.join(
            self.home, "trace")
        self.env.environ[TRACE_ENV] = trace
        self.env.runner = fake_gh({"1": full_jobs("success")})
        with mock.patch.object(merge_lane, "MAX_UNVERIFIED", 3):
            for step, name in (("c0", "code0"), ("c1", "code1"),
                               ("c2", "code2"), ("doc", "docs/note.md")):
                self.assertIsNone(self.land("step-" + step, name))
                if step == "c0":
                    first = git(self.main, "rev-parse", "HEAD")
            self.assertIn("3 code merges", self.land("step-x", "codex"))
            write(os.path.join(self.dashboard, "ci.json"), json.dumps([{
                "run": "1", "workflow": "CI", "commit": first[:8],
                "result": "success", "trigger": "push",
                "started": "2026-10-27T00:00:00Z"}]))
            self.assertIsNone(self.attempt("step-x"))
            self.assertIn("3 code merges", self.land("step-y", "codey"))
            write_pass(self.dashboard, git(self.main, "rev-parse", "HEAD"))
            self.assertIsNone(self.attempt("step-y"))

        with open(trace, encoding="utf-8") as f:
            events = [json.loads(line) for line in f]
        self.assertEqual(
            [(e["ev"], e.get("unverified", e.get("at"))) for e in events],
            [("merge_code", 0), ("merge_code", 1), ("merge_code", 2),
             ("merge_doc", 3), ("refuse", 3), ("pass", 1),
             ("merge_code", 2), ("pass", 1), ("refuse", 3), ("pass", 5),
             ("merge_code", 0)])
        self.assertEqual({e["n"] for e in events}, {3})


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

        self.assertEqual(status, 1)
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

        self.assertEqual(status, 1)
        for part in ("global", ".bazelrc", "//tools:b_test"):
            self.assertIn(part, out)
        self.assertEqual(self.state(), before)

    def test_a_dirty_main_checkout_is_reported(self):
        commit(self.lane, "1.2: change a", name="tools/a.cc")
        write(os.path.join(self.main, "tools/repo_shape.py"), "# edited\n")
        before = self.state()

        status, out, _ = self.check()

        self.assertEqual(status, 1)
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

        self.assertEqual(status, 1)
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

        self.assertEqual(status, 1)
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

        self.assertEqual(status, 1)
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

        self.assertEqual(status, 1)
        self.assertIn("nested", out)
        self.assertEqual(self.state(), before)
        with self.assertRaises(merge_lane.Refusal):
            merge_lane.merge_lane(self.env, "3", "step-F2")

    def test_a_file_above_an_untracked_one_has_one_reason(self):
        commit(self.lane, "1.2: add a", name="a")
        write(os.path.join(self.main, "a/b"), "mine\n")

        status, out, _ = self.check()

        self.assertEqual(status, 1)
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

        self.assertEqual(status, 1)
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

        self.assertEqual(status, 1)
        self.assertTrue(out.startswith("refused:"), out)
        self.assertEqual(err, "")

    def test_a_missing_branch_or_lane_is_reported(self):
        status, out, _ = self.check(branch="step-none")
        self.assertEqual(status, 1)
        self.assertIn("step-none", out)

        status, out, _ = self.check(lane="9")
        self.assertEqual(status, 1)
        self.assertIn("lane-9", out)


class PremergeTest(lane_fixture.LaneFixture):
    """A code merge needs a passing pre-merge record for the tree it lands
    (tools/agents/README.md, "The pre-merge record")."""

    TESTS = {"small": {"executed": 3, "cached": 2},
             "medium": {"executed": 0, "cached": 4}}

    def setUp(self):
        super().setUp()
        git(self.lane, "checkout", "-q", "-b", "step-1")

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

    def test_a_merge_of_docs_only_traces_no_check(self):
        commit(self.lane, "1.2: plan", name="docs/plan/notes/x.md")
        self.env.environ[EVIDENCE_TRACE_ENV] = os.path.join(
            self.home, "evidence.jsonl")

        self.merge()

        self.assertEqual(self.trace_events(), [])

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

    def test_merges_a_change_of_docs_only_without_a_record(self):
        tip = commit(self.lane, "1.2: plan", name="docs/plan/notes/x.md")

        self.merge()

        self.assertEqual(git(self.main, "rev-parse", "HEAD"), tip)

    def test_a_docs_build_file_or_a_markdown_file_outside_docs_is_code(self):
        # The broken-main rule's classification (is_docs): a BUILD file or
        # .bzl file is a build input wherever it is, and tests read the
        # README files outside docs/.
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

    def test_refuses_a_part_whose_base_is_not_main_or_before_it(self):
        self.cpp_commit()
        tip = git(self.lane, "rev-parse", "HEAD")
        for base in (tip, "0" * 40, "not a commit"):
            with self.subTest(base=base):
                self.record(part={"base": base})
                self.assert_no_answer("coverage_stale")
                os.unlink(self.env.environ[EVIDENCE_TRACE_ENV])

    def test_accepts_a_part_whose_base_is_before_main(self):
        # The lane's origin/main was older than main: a larger range, still
        # one that holds everything the merge changes.
        base = git(self.main, "rev-parse", "HEAD")
        commit(self.main, "1.2: main moves", name="docs/x.md")
        git(self.lane, "fetch", "-q", self.main, "main")
        git(self.lane, "rebase", "-q", "FETCH_HEAD")
        tip = commit(self.lane, "1.3: lane work", name="dcfs/a.cc")
        self.record(part={"base": base})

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


if __name__ == "__main__":
    unittest.main()
