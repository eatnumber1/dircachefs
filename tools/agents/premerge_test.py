# SPDX-License-Identifier: MIT
"""Tests for premerge.py and its use by bazel_gate.py (tools/agents/README.md,
"The pre-merge record").

The command classifier is a table of command lines; the record is written
against real git repositories in a temporary directory, with a fake `bazel`
that writes the build event file Bazel would.
"""

import json
import os
import pathlib
import stat
import subprocess
import sys
import tempfile
import textwrap
import unittest
from unittest import mock

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import dashboard_lanes  # noqa: E402
import premerge  # noqa: E402

GATE = pathlib.Path(__file__).resolve().parent / "bazel_gate.py"
GIT_IDENTITY = {
    "GIT_AUTHOR_NAME": "t", "GIT_AUTHOR_EMAIL": "t@example.com",
    "GIT_COMMITTER_NAME": "t", "GIT_COMMITTER_EMAIL": "t@example.com",
}
NOW = "2026-10-30T12:00:00Z"
PREMERGE = ["test", "--config=presubmit", "//..."]
FAIL_NO_ANSWER = "docs/rules/process/fail-no-answer.md"
# The file the evidence events are appended to (premerge.TRACE_ENV).
TRACE_ENV = "DCFS_EVIDENCE_TRACE"


def git(repo, *args):
    return subprocess.run(
        ["git", "-C", str(repo), *args], check=True, capture_output=True,
        text=True, env={**os.environ, **GIT_IDENTITY}).stdout.strip()


def write(path, text):
    pathlib.Path(path).parent.mkdir(parents=True, exist_ok=True)
    pathlib.Path(path).write_text(text, encoding="utf-8")


def configured(label, size):
    # A target that is no test has no testSize.
    body = {"targetKind": "py_test rule"}
    if size:
        body["testSize"] = size
    return {"id": {"targetConfigured": {"label": label}}, "configured": body}


def summary(label, status="PASSED", runs=1, cached=0):
    # Bazel's JSON leaves out a zero (totalNumCached) as proto3 does.
    body = {"totalRunCount": runs, "overallStatus": status}
    if cached:
        body["totalNumCached"] = cached
    return {"id": {"testSummary": {"label": label,
                                   "configuration": {"id": "c"}}},
            "testSummary": body}


def skipped(label):
    # An incompatible target: Bazel skips its build and gives it no summary.
    return {"id": {"targetCompleted": {"label": label}},
            "aborted": {"reason": "SKIPPED",
                        "description": "Target %s build was skipped." % label}}


def bep_text(*events):
    return "".join(json.dumps(event) + "\n" for event in events)


GOOD_BEP = bep_text(
    {"id": {"started": {}}},
    configured("//a:one_test", "SMALL"),
    configured("//a:two_test", "SMALL"),
    configured("//a:three_test", "MEDIUM"),
    configured("//a:lib", ""),
    summary("//a:one_test"),
    summary("//a:two_test", cached=1),
    summary("//a:three_test", cached=1),
    {"id": {"buildFinished": {}}})
GOOD_TESTS = {"small": {"executed": 1, "cached": 1},
              "medium": {"executed": 0, "cached": 1}}
# The counts of the record, which the model's Check reads
# (formal/mergegate_combined.tla of commit 3308282b): the listing, the results
# with a cached one counted, the tests Bazel skipped, and the marker.
GOOD_COUNTS = {"listed": 3, "executed": 3, "skipped": 0, "marker": True}


class ClassifierTest(unittest.TestCase):

    def test_the_premerge_command_and_the_flags_that_cannot_narrow_it(self):
        accepted = [
            PREMERGE,
            ["--output_base=/x", "test", "--config=presubmit", "//..."],
            ["--batch", "test", "--config=presubmit", "//..."],
            ["test", "//...", "--config=presubmit"],
            ["test", "--config=agent", "--config=presubmit", "//..."],
            ["test", "--config=presubmit", "--test_output=errors",
             "--ui_event_filters=+info,+stdout,+stderr,+fail",
             "--local_test_jobs=2", "--jobs=4", "--local_resources=cpu=4",
             "--test_summary=terse", "--noshow_progress", "--curses=no",
             "--color=no", "--keep_going", "-k", "--verbose_failures",
             "//..."],
            ["test", "--config=presubmit", "--nocache_test_results", "//..."],
            ["test", "--config=presubmit", "--cache_test_results=no",
             "//..."],
        ]
        for args in accepted:
            with self.subTest(args=args):
                self.assertTrue(premerge.is_premerge_command(args))

    def test_anything_that_narrows_the_set_is_no_premerge_run(self):
        narrowing = [
            ["test", "--config=presubmit", "--test_tag_filters=-e2e", "//..."],
            ["test", "--config=presubmit", "--test_size_filters=small",
             "//..."],
            ["test", "--config=presubmit", "--test_lang_filters=py", "//..."],
            ["test", "--config=presubmit", "--test_timeout_filters=short",
             "//..."],
            ["test", "--config=presubmit", "--test_filter=Foo", "//..."],
            ["test", "--config=presubmit", "--build_tests_only", "//..."],
            ["test", "--config=presubmit", "--target_pattern_file=f"],
            ["test", "--config=presubmit", "//tools/..."],
            ["test", "--config=presubmit", "//...", "//tools:x"],
            ["test", "--config=presubmit", "//...", "-//dcfs/..."],
            ["test", "--config=presubmit", "--", "//..."],
            ["test", "--config=presubmit"],
            ["test", "--config=fast", "//..."],
            ["test", "--config=presubmit", "--config=fast", "//..."],
            ["test", "//..."],
            # the tier is named once, as the README table says
            ["test", "--config=presubmit", "--config=presubmit", "//..."],
        ]
        for args in narrowing:
            with self.subTest(args=args):
                self.assertFalse(premerge.is_premerge_command(args))

    def test_anything_that_changes_the_build_or_the_verdict_is_refused(self):
        changing = [
            ["test", "--config=presubmit", "--config=asan", "//..."],
            ["test", "--config=presubmit", "--define=a=b", "//..."],
            ["test", "--config=presubmit", "--copt=-O0", "//..."],
            ["test", "--config=presubmit", "--platforms=//x:y", "//..."],
            ["test", "--config=presubmit", "--test_env=A=b", "//..."],
            ["test", "--config=presubmit", "--test_arg=x", "//..."],
            ["test", "--config=presubmit", "--test_timeout=999", "//..."],
            ["test", "--config=presubmit", "--runs_per_test=2", "//..."],
            ["test", "--config=presubmit", "--flaky_test_attempts=3",
             "//..."],
            ["test", "--config=presubmit", "-c", "opt", "//..."],
            ["test", "--config=presubmit", "--compilation_mode=opt", "//..."],
            ["test", "--config=presubmit",
             "--build_event_json_file=/x", "//..."],
            ["test", "--config=presubmit", "--unknown_future_flag", "//..."],
            # one spelling per flag: a bare flag takes no =value and a
            # valued one needs it
            ["test", "--config=presubmit", "--keep_going=yes", "//..."],
            ["test", "--config=presubmit", "--verbose_failures=1", "//..."],
            ["test", "--config=presubmit", "--show_progress=yes", "//..."],
            ["test", "--config=presubmit", "--cache_test_results", "//..."],
            ["test", "--config=presubmit", "--test_output", "//..."],
        ]
        for args in changing:
            with self.subTest(args=args):
                self.assertFalse(premerge.is_premerge_command(args))

    def test_other_commands_and_spellings_are_refused(self):
        other = [
            [],
            ["build", "--config=presubmit", "//..."],
            ["coverage", "--config=presubmit", "//..."],
            ["run", "--config=presubmit", "//..."],
            ["query", "//..."],
            # a flag value in a separate word is not read
            ["test", "--config", "presubmit", "//..."],
            ["test", "--config=presubmit", "--test_output", "errors",
             "//..."],
            ["--bazelrc=/x", "test", "--config=presubmit", "//..."],
            ["--output_base", "/x", "test", "--config=presubmit", "//..."],
            ["--unknown_startup=1", "test", "--config=presubmit", "//..."],
        ]
        for args in other:
            with self.subTest(args=args):
                self.assertFalse(premerge.is_premerge_command(args))

    def test_each_flag_has_one_spelling_and_the_readme_names_it(self):
        self.assertEqual(premerge.VALUED_FLAGS & premerge.BARE_FLAGS,
                         frozenset())
        self.assertEqual(premerge.STARTUP_VALUED & premerge.STARTUP_BARE,
                         frozenset())
        text = (pathlib.Path(__file__).resolve().parent
                / "README.md").read_text(encoding="utf-8")
        start = text.index("### The pre-merge record")
        section = text[start:text.index("\n## ", start)]
        spelled = (
            [name + "=" for name in premerge.VALUED_FLAGS
             | premerge.STARTUP_VALUED]
            + sorted(premerge.BARE_FLAGS | premerge.STARTUP_BARE)
            + ["--config=" + name for name in premerge.QUIET_CONFIGS])
        for flag in spelled:
            with self.subTest(flag=flag):
                self.assertIn("`%s`" % flag, section)

    def test_the_text_a_refusal_names_is_a_command_that_classifies(self):
        words = premerge.COMMAND.split()
        self.assertEqual(
            words[:4], ["python3", "-I", "tools/agents/bazel_gate.py",
                        "bazel"])
        self.assertTrue(premerge.is_premerge_command(words[4:]))


class CountTest(unittest.TestCase):

    def count(self, text):
        with tempfile.TemporaryDirectory() as directory:
            path = os.path.join(directory, "bep.json")
            write(path, text)
            evidence = premerge.count_evidence(path)
            return None if evidence is None else evidence["tests"]

    def test_executed_and_cached_tests_are_counted_per_size(self):
        self.assertEqual(self.count(GOOD_BEP), GOOD_TESTS)

    def test_a_test_of_another_size_is_counted_under_its_size(self):
        got = self.count(bep_text(
            configured("//a:big_test", "LARGE"), summary("//a:big_test")))
        self.assertEqual(got, {"large": {"executed": 1, "cached": 0}})

    def test_a_summary_without_a_configured_event_is_size_unknown(self):
        got = self.count(bep_text(summary("//a:x_test")))
        self.assertEqual(got, {"unknown": {"executed": 1, "cached": 0}})

    def test_no_file_no_json_or_no_event_is_unknown(self):
        self.assertIsNone(premerge.count_evidence("/nonexistent/bep.json"))
        self.assertIsNone(self.count("not json\n"))
        self.assertIsNone(self.count(""))

    def test_a_configured_test_with_no_result_counts_no_result(self):
        self.assertEqual(
            self.count(bep_text(configured("//a:t", "SMALL"))), {})

    def test_a_line_that_is_json_but_no_event_is_unknown(self):
        self.assertIsNone(self.count("[1]\n"))


class RepoCase(unittest.TestCase):
    """A git repository with a Bazel workspace and a dashboard directory."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = pathlib.Path(tmp.name)
        self.repo = self.root / "lane-1"
        self.dashboard = str(self.root / "dashboard")
        self.repo.mkdir()
        git(self.repo, "init", "-q", "-b", "main")
        write(self.repo / "MODULE.bazel", "module(name = 'x')\n")
        git(self.repo, "add", "-A")
        git(self.repo, "commit", "-q", "-m", "1.1: initial")
        write(self.repo / ".gitignore", "bazel-*\n")
        git(self.repo, "add", "-A")
        git(self.repo, "commit", "-q", "-m", "1.1: ignore")
        self.bep = str(self.root / "bep.json")
        write(self.bep, GOOD_BEP)

    def tree(self):
        return git(self.repo, "rev-parse", "HEAD^{tree}")

    def start(self):
        return premerge.Run(str(self.repo), self.dashboard, now=lambda: NOW)

    def record(self, tree=None):
        path = premerge.record_path(self.dashboard, tree or self.tree())
        if not os.path.exists(path):
            return None
        with open(path, encoding="utf-8") as f:
            return json.load(f)

    def reason_of(self, record):
        """The shape premerge.problem gives the record of this tree."""
        return getattr(premerge.problem(record, self.tree()), "reason", None)

    def written(self, tree=None):
        record = self.record(tree)
        self.assertIsNotNone(record, "no record was written")
        return record


class RunTest(RepoCase):

    def test_a_pass_on_a_clean_tree_is_recorded_under_the_tree(self):
        run = self.start()
        message = run.finish(0, self.bep)

        self.assertEqual(self.record(), {
            "tree": self.tree(), "commit": git(self.repo, "rev-parse", "HEAD"),
            "result": "pass", "date": NOW, "command": premerge.COMMAND,
            "tests": GOOD_TESTS, **GOOD_COUNTS})
        self.assertIn(premerge.record_path(self.dashboard, self.tree()),
                      message)
        self.assertEqual(
            os.listdir(os.path.join(self.dashboard, premerge.RECORD_DIR)),
            [self.tree() + ".json"])

    def test_the_record_is_keyed_by_the_tree_not_the_commit(self):
        first = self.tree()
        git(self.repo, "commit", "-q", "--amend", "-m", "1.1: reworded")
        self.assertEqual(self.tree(), first)
        self.start().finish(0, self.bep)

        self.assertEqual(self.written(first)["tree"], first)

    def test_a_failing_bazel_writes_nothing(self):
        for status in (1, 3, 4, 137):
            with self.subTest(status=status):
                message = self.start().finish(status, self.bep)
                self.assertIsNone(self.record())
                self.assertIn("exit", message)

    def test_a_dirty_tree_at_the_start_writes_nothing(self):
        for name, change in (
                ("untracked", lambda: write(self.repo / "new.cc", "x\n")),
                ("modified", lambda: write(self.repo / "MODULE.bazel", "x\n")),
                ("staged", lambda: (write(self.repo / "s.cc", "x\n"),
                                    git(self.repo, "add", "s.cc")))):
            with self.subTest(name=name):
                change()
                message = self.start().finish(0, self.bep)
                self.assertIsNone(self.record())
                self.assertIn("not clean", message)
                git(self.repo, "reset", "-q", "--hard")
                git(self.repo, "clean", "-fdq")

    def test_a_tree_made_dirty_during_the_run_writes_nothing(self):
        run = self.start()
        write(self.repo / "during.cc", "x\n")
        message = run.finish(0, self.bep)

        self.assertIsNone(self.record())
        self.assertIn("not clean", message)

    def test_a_file_ignored_by_git_is_no_dirt(self):
        run = self.start()
        write(self.repo / "bazel-out" / "x", "x\n")
        run.finish(0, self.bep)

        self.assertIsNotNone(self.record())

    def test_a_head_that_moved_during_the_run_writes_nothing(self):
        run = self.start()
        write(self.repo / "during.cc", "x\n")
        git(self.repo, "add", "-A")
        git(self.repo, "commit", "-q", "-m", "1.1: during")
        message = run.finish(0, self.bep)

        self.assertIsNone(self.record())
        self.assertIsNone(self.record(self.tree()))
        self.assertIn("HEAD", message)

    def test_a_git_failure_is_a_failure(self):
        outside = self.root / "no-repo"
        outside.mkdir()
        # The temporary directory may itself be in a git work tree (TMPDIR in
        # a checkout): git stops climbing at the ceiling (git(1),
        # GIT_CEILING_DIRECTORIES).
        with mock.patch.dict(os.environ,
                             {"GIT_CEILING_DIRECTORIES": str(self.root)}):
            run = premerge.Run(str(outside), self.dashboard, now=lambda: NOW)
            message = run.finish(0, self.bep)

        self.assertFalse(os.path.exists(self.dashboard))
        self.assertIn("git", message)

    def test_a_repository_without_a_workspace_at_its_root_writes_nothing(
            self):
        git(self.repo, "rm", "-q", "MODULE.bazel")
        git(self.repo, "commit", "-q", "-m", "1.1: no workspace")
        message = self.start().finish(0, self.bep)

        self.assertIsNone(self.record())
        self.assertIn("workspace", message)

    def test_a_subdirectory_of_the_repository_is_the_same_workspace(self):
        sub = self.repo / "sub"
        sub.mkdir()
        premerge.Run(str(sub), self.dashboard).finish(0, self.bep)

        self.assertEqual(self.written()["result"], "pass")

    def test_a_summary_that_cannot_be_read_records_unknown(self):
        for text in (None, "garbage\n", ""):
            with self.subTest(text=text):
                path = self.bep
                if text is None:
                    os.unlink(self.bep)
                else:
                    write(self.bep, text)
                self.start().finish(0, path)
                self.assertEqual(self.written()["tests"], "unknown")
                self.assertEqual(self.written()["result"], "pass")
                write(self.bep, GOOD_BEP)

    def test_a_second_run_replaces_the_record_whole(self):
        self.start().finish(0, self.bep)
        write(self.bep, bep_text(configured("//a:t", "SMALL"),
                                 summary("//a:t")))
        self.start().finish(0, self.bep)

        self.assertEqual(self.written()["tests"],
                         {"small": {"executed": 1, "cached": 0}})

    def test_the_record_holds_the_listing_and_the_results_of_the_run(self):
        # Two tests ran, one came from the cache; a test of another size is
        # not in the pre-merge tier, and an incompatible one is skipped.
        write(self.bep, bep_text(
            configured("//a:one_test", "SMALL"),
            configured("//a:two_test", "MEDIUM"),
            configured("//a:three_test", "SMALL"),
            configured("//a:big_test", "LARGE"),
            configured("//a:other_test", "SMALL"),
            summary("//a:one_test"),
            summary("//a:two_test"),
            summary("//a:three_test", cached=1),
            skipped("//a:other_test")))
        self.start().finish(0, self.bep)

        record = self.written()
        self.assertEqual(
            {k: record.get(k) for k in ("listed", "executed", "skipped")},
            {"listed": 3, "executed": 3, "skipped": 1})

    def test_a_fully_cached_run_is_all_results_not_zero(self):
        # Bazel prints "Executed 0 out of 19 tests: 19 tests pass." for it,
        # and a reader of that line took it for zero tests.
        labels = ["//a:t%d_test" % k for k in range(19)]
        write(self.bep, bep_text(
            *[configured(label, "SMALL") for label in labels],
            *[summary(label, cached=1) for label in labels]))
        self.start().finish(0, self.bep)

        record = self.written()
        self.assertEqual(
            (record.get("listed"), record.get("executed")), (19, 19))
        self.assertEqual(record["tests"],
                         {"small": {"executed": 0, "cached": 19}})
        self.assertIsNone(premerge.problem(record, self.tree()))

    def test_a_run_that_lists_no_test_records_an_empty_listing(self):
        write(self.bep, bep_text(
            configured("//a:lib", ""), configured("//a:big_test", "LARGE"),
            {"id": {"buildFinished": {}}}))
        self.start().finish(0, self.bep)

        record = self.written()
        self.assertEqual(
            (record.get("listed"), record.get("executed")), (0, 0))
        self.assertEqual(self.reason_of(record), "empty")

    def test_a_listed_test_with_no_result_shows_in_the_counts(self):
        write(self.bep, bep_text(
            configured("//a:one_test", "SMALL"),
            configured("//a:two_test", "SMALL"),
            configured("//a:three_test", "SMALL"),
            summary("//a:one_test"), summary("//a:two_test")))
        self.start().finish(0, self.bep)

        record = self.written()
        self.assertEqual(
            (record.get("listed"), record.get("executed")), (3, 2))
        self.assertEqual(self.reason_of(record), "count_mismatch")

    def test_a_run_killed_before_the_marker_leaves_a_record_without_one(self):
        # The marker is written after the record's body, in a second write; a
        # kill between the two is a record that is no answer.
        writes = []
        real = premerge.write_record

        def killed_at_the_second(directory, record):
            writes.append(dict(record))
            if len(writes) == 2:
                raise KeyboardInterrupt
            return real(directory, record)

        with mock.patch.object(premerge, "write_record", killed_at_the_second):
            with self.assertRaises(KeyboardInterrupt):
                self.start().finish(0, self.bep)

        self.assertEqual([w.get("marker") for w in writes], [False, True])
        self.assertIs(self.written().get("marker"), False)
        self.assertEqual(self.reason_of(self.written()), "no_marker")

    def test_the_marker_is_written_after_the_summary_is_parsed(self):
        # An unreadable summary is parsed after Bazel's exit too: the record
        # then says so, with the marker, and merge_lane refuses its counts.
        write(self.bep, "garbage\n")
        self.start().finish(0, self.bep)

        record = self.written()
        self.assertEqual(record["tests"], "unknown")
        self.assertIs(record.get("marker"), True)
        self.assertEqual(self.reason_of(record), "unparseable")

    def test_the_dashboard_is_the_one_merge_lane_reads(self):
        for environ in ({"HOME": "/h"},
                        {"HOME": "/h", "DCFS_DASHBOARD_DIR": "/d"}):
            with self.subTest(environ=environ):
                self.assertEqual(
                    premerge.dashboard_dir(environ),
                    dashboard_lanes.Env.from_environ(environ).dashboard_dir)


class ProblemTest(unittest.TestCase):

    def record(self, **changes):
        return dict({"tree": "T", "commit": "C", "result": "pass",
                     "date": NOW, "command": premerge.COMMAND,
                     "tests": GOOD_TESTS, **GOOD_COUNTS}, **changes)

    def reason(self, record, tree="T"):
        """The shape premerge.problem gives a record (None: it has none)."""
        return getattr(premerge.problem(record, tree), "reason", None)

    def test_a_passing_record_for_the_tree_has_no_problem(self):
        self.assertIsNone(premerge.problem(self.record(), "T"))

    def test_each_way_a_record_is_unusable_is_named(self):
        cases = [
            (self.record(tree="OTHER"), "another tree"),
            (self.record(result="fail"), "not pass"),
            (self.record(result=None), "not pass"),
            (self.record(tests="unknown"), "unknown"),
            (self.record(tests=None), "unknown"),
            (self.record(tests={}, listed=0, executed=0), "no test"),
            (self.record(tests={"small": {"executed": 0, "cached": 0}},
                         listed=0, executed=0), "no test"),
            (self.record(tests={"small": "many"}), "unknown"),
            ([1], "not a record"),
            (None, "not a record"),
        ]
        for record, why in cases:
            with self.subTest(record=record):
                self.assertIn(why, premerge.problem(record, "T"))

    def test_the_message_of_a_shape_names_the_rule_and_the_shape(self):
        cases = [
            (self.record(listed=0, executed=0, tests={}), "empty"),
            (self.record(executed=2), "count_mismatch"),
            (self.record(marker=False), "no_marker"),
            (self.record(tree="OTHER"), "stale_tree"),
            (self.record(listed="3"), "unparseable"),
        ]
        for record, reason in cases:
            with self.subTest(reason=reason):
                why = premerge.problem(record, "T")
                self.assertIsNotNone(why)
                self.assertIn(FAIL_NO_ANSWER, why)
                self.assertIn("`%s`" % reason, why)

    def test_an_empty_listing_is_no_answer(self):
        # Nothing was listed, so nothing failed: not a pass.
        for changes in ({"listed": 0, "executed": 0, "tests": {}},
                        {"listed": 0, "executed": 0}):
            with self.subTest(changes=changes):
                self.assertEqual(
                    self.reason(self.record(**changes)), "empty")

    def test_fewer_or_more_results_than_listed_is_no_answer(self):
        # "Executed 0 out of 19" read as the count of results is 0 of 19.
        counts = {"small": {"executed": 0, "cached": 19}}
        for listed, executed in ((19, 0), (19, 18), (3, 4)):
            with self.subTest(listed=listed, executed=executed):
                self.assertEqual(
                    self.reason(self.record(listed=listed, executed=executed,
                                            tests=counts)),
                    "count_mismatch")

    def test_cached_results_are_results(self):
        counts = {"small": {"executed": 0, "cached": 19}}
        self.assertIsNone(premerge.problem(
            self.record(listed=19, executed=19, tests=counts), "T"))

    def test_a_record_without_the_completion_marker_is_no_answer(self):
        for marker in (False, None, "yes", 1):
            with self.subTest(marker=marker):
                self.assertEqual(
                    self.reason(self.record(marker=marker)), "no_marker")
        without = self.record()
        del without["marker"]
        self.assertEqual(self.reason(without), "no_marker")

    def test_a_record_of_another_tree_is_no_answer(self):
        self.assertEqual(
            self.reason(self.record(tree="OTHER")), "stale_tree")

    def test_a_record_that_cannot_be_read_is_no_answer(self):
        cases = [
            [1], None, "text", {}, self.record(listed="3"),
            self.record(listed=-1), self.record(executed=None),
            self.record(listed=True, executed=True),
            self.record(tests="unknown"), self.record(result="fail"),
            self.record(tests={"small": "many"}),
            # the counts of the sizes are not the executed count
            self.record(tests={"small": {"executed": 1, "cached": 0}}),
        ]
        for record in cases:
            with self.subTest(record=record):
                self.assertEqual(self.reason(record), "unparseable")


FAKE_BAZEL = """#!/bin/sh
printf '%s\\n' "$@" >| "$FAKE_ARGS"
for a in "$@"; do
  case "$a" in --build_event_json_file=*) bep="${a#*=}" ;; esac
done
[ -n "$bep" ] && cp "$FAKE_BEP" "$bep"
[ -n "$FAKE_DIRTY" ] && echo x >| "$FAKE_DIRTY"
exit ${FAKE_STATUS:-0}
"""


class GateTest(RepoCase):
    """bazel_gate.py as a process, with the gate off (the default) or on."""

    def setUp(self):
        super().setUp()
        self.fake = self.root / "bin" / "bazel"
        write(self.fake, FAKE_BAZEL)
        self.fake.chmod(self.fake.stat().st_mode | stat.S_IXUSR)
        self.args_file = self.root / "args"

    def run_gate(self, args, gated=False, status=0, dirty=None, trace=None):
        environ = {k: v for k, v in os.environ.items()
                   if not k.startswith("DCFS_")}
        environ.update(
            DCFS_DASHBOARD_DIR=self.dashboard, FAKE_ARGS=str(self.args_file),
            FAKE_BEP=self.bep, FAKE_STATUS=str(status))
        if dirty:
            environ["FAKE_DIRTY"] = str(dirty)
        if trace:
            environ[TRACE_ENV] = str(trace)
        if gated:
            environ["DCFS_BAZEL_GATE"] = "1"
            script = textwrap.dedent("""
                import sys
                sys.path.insert(0, %r)
                import pathlib, bazel_gate
                sys.exit(bazel_gate.main(sys.argv[1:],
                                         pathlib.Path(%r)))
                """) % (str(GATE.parent), str(self.root / "slots"))
            command = [sys.executable, "-I", "-c", script]
        else:
            command = [sys.executable, "-I", str(GATE)]
        return subprocess.run(
            command + [str(self.fake)] + args, cwd=self.repo, check=False,
            capture_output=True, text=True, env=environ)

    def seen_args(self):
        return self.args_file.read_text(encoding="utf-8").split()

    def test_the_premerge_command_records_a_pass(self):
        done = self.run_gate(PREMERGE)

        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual(self.written()["result"], "pass")
        self.assertEqual(self.written()["tests"], GOOD_TESTS)
        args = self.seen_args()
        self.assertEqual(args[:3], PREMERGE)
        self.assertEqual(len([a for a in args if a.startswith(
            "--build_event_json_file=")]), 1)
        self.assertIn("premerge record", done.stderr)

    def test_the_premerge_command_records_a_pass_with_the_gate_on(self):
        done = self.run_gate(PREMERGE, gated=True)

        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual(self.written()["tests"], GOOD_TESTS)
        self.assertIn("--build_event_json_file=",
                      " ".join(self.seen_args()))

    def test_a_failing_run_exits_with_bazels_status_and_records_nothing(self):
        for gated in (False, True):
            with self.subTest(gated=gated):
                done = self.run_gate(PREMERGE, gated=gated, status=3)
                self.assertEqual(done.returncode, 3)
                self.assertIsNone(self.record())

    def test_a_tree_dirtied_by_the_run_records_nothing(self):
        done = self.run_gate(PREMERGE, dirty=self.repo / "made.txt")

        self.assertEqual(done.returncode, 0)
        self.assertIsNone(self.record())
        self.assertIn("no premerge record", done.stderr)

    def test_a_dirty_tree_still_runs_bazel(self):
        write(self.repo / "wip.cc", "x\n")
        done = self.run_gate(PREMERGE)

        self.assertEqual(done.returncode, 0)
        self.assertIsNone(self.record())
        self.assertEqual(self.seen_args()[:3], PREMERGE)

    def events(self, trace):
        if not os.path.exists(trace):
            return []
        with open(trace, encoding="utf-8") as f:
            return [json.loads(line) for line in f]

    def test_the_run_traces_the_record_it_wrote_before_and_after_the_marker(
            self):
        trace = self.root / "evidence.jsonl"
        for gated in (False, True):
            with self.subTest(gated=gated):
                trace.unlink(missing_ok=True)
                done = self.run_gate(PREMERGE, gated=gated, trace=trace)

                self.assertEqual(done.returncode, 0, done.stderr)
                self.assertEqual(premerge.TRACE_ENV, TRACE_ENV)
                events = self.events(trace)
                self.assertEqual(
                    [(e["ev"], e["marker"]) for e in events],
                    [("record", False), ("record", True)])
                for event in events:
                    self.assertEqual(
                        {k: event.get(k) for k in
                         ("tree", "listed", "executed")},
                        {"tree": self.tree(), "listed": 3, "executed": 3})

    def test_a_run_that_writes_no_record_traces_no_record(self):
        trace = self.root / "evidence.jsonl"
        self.run_gate(PREMERGE, status=3, trace=trace)
        self.run_gate(PREMERGE, dirty=self.repo / "made.txt", trace=trace)
        self.run_gate(["test", "//tools/..."], trace=trace)

        self.assertEqual(self.events(trace), [])

    def test_other_commands_are_untouched_and_record_nothing(self):
        for args in (["test", "//tools/..."],
                     ["test", "--config=fast", "//..."],
                     ["test", "--config=presubmit", "--test_tag_filters=x",
                      "//..."]):
            for gated in (False, True):
                with self.subTest(args=args, gated=gated):
                    done = self.run_gate(args, gated=gated)
                    self.assertEqual(done.returncode, 0, done.stderr)
                    self.assertIsNone(self.record())
                    self.assertFalse(
                        [a for a in self.seen_args()
                         if a.startswith("--build_event")])
                    self.assertNotIn("premerge", done.stderr)


if __name__ == "__main__":
    unittest.main()
