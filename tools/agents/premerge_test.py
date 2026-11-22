# SPDX-License-Identifier: MIT
"""Tests for premerge.py and its use by bazel_gate.py (tools/agents/README.md,
"The pre-merge record").

The command classifier is a table of command lines; the record is written
against real git repositories in a temporary directory, with a fake `bazel`
that writes the build event file Bazel would.
"""

import hashlib
import io
import json
import os
import pathlib
import shutil
import signal
import stat
import subprocess
import sys
import tempfile
import textwrap
import unittest
from unittest import mock

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import bazel_gate  # noqa: E402
import dashboard_lanes  # noqa: E402
import diff_coverage_check  # noqa: E402
import diff_coverage_run  # noqa: E402
import merge_lane  # noqa: E402
import premerge  # noqa: E402
import python_script  # noqa: E402

GATE = pathlib.Path(__file__).resolve().parent / "bazel_gate.py"
GIT_IDENTITY = {
    "GIT_AUTHOR_NAME": "t", "GIT_AUTHOR_EMAIL": "t@example.com",
    "GIT_COMMITTER_NAME": "t", "GIT_COMMITTER_EMAIL": "t@example.com",
}
NOW = "2026-10-30T12:00:00Z"
# The base a call of coverage_problem is given where the part has none (an
# error before a range was measured): the check does not get as far as it.
UNREACHED_BASE = "0" * 40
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


def tree_snapshot(top):
    """{path below top: what it is} of everything in the worktree `top`
    except the .git directory: a directory, a symlink and its target, or a
    file and the hash of its content and its mode. Ignored files are in it:
    a check that writes into the tree it produces evidence for changes it,
    whether or not git would list the write."""
    top = pathlib.Path(top)
    snapshot = {}
    for directory, names, files in os.walk(top):
        names[:] = [n for n in names if n != ".git" or directory != str(top)]
        for name in names + files:
            path = pathlib.Path(directory) / name
            key = str(path.relative_to(top))
            if path.is_symlink():
                snapshot[key] = ("link", os.readlink(path))
            elif path.is_dir():
                snapshot[key] = ("dir", stat.S_IMODE(path.lstat().st_mode))
            else:
                snapshot[key] = (
                    "file", hashlib.sha256(path.read_bytes()).hexdigest(),
                    stat.S_IMODE(path.lstat().st_mode))
    return snapshot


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
        write(self.repo / ".git/info/exclude", "/.review/\n")
        write(self.repo / "MODULE.bazel", "module(name = 'x')\n")
        git(self.repo, "add", "-A")
        git(self.repo, "commit", "-q", "-m", "1.1: initial")
        write(self.repo / ".gitignore", "bazel-*\n")
        git(self.repo, "add", "-A")
        git(self.repo, "commit", "-q", "-m", "1.1: ignore")
        # What a lane clone has: `origin`, the repository it was cloned from
        # (the main checkout), and main as it was when the lane was set up.
        self.origin = self.root / "main.git"
        git(self.root, "clone", "-q", "--bare", str(self.repo),
            str(self.origin))
        git(self.repo, "remote", "add", "origin", str(self.origin))
        git(self.repo, "fetch", "-q", "origin")
        self.bep = str(self.root / "bep.json")
        write(self.bep, GOOD_BEP)

    def main_moves(self, name="tools/later.cc"):
        """Main (`origin`'s main) takes a commit that the lane has not
        fetched: its origin/main stays as it was. Returns the new tip."""
        other = self.root / "other-clone"
        git(self.root, "clone", "-q", str(self.origin), str(other))
        write(other / name, "int later;\n")
        git(other, "add", "-A")
        git(other, "commit", "-q", "-m", "1.9: main moves")
        git(other, "push", "-q", "origin", "HEAD:main")
        return git(other, "rev-parse", "HEAD")

    def rebase_on_main_without_fetching_the_ref(self, tip):
        """What a lane does when it takes main by its path
        (`git fetch <path> main`): the commits come, origin/main does not
        move."""
        git(self.repo, "fetch", "-q", str(self.origin), "main")
        self.assertEqual(git(self.repo, "rev-parse", "FETCH_HEAD"), tip)
        git(self.repo, "rebase", "-q", "FETCH_HEAD")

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

    def test_failed_targets_are_pinned_to_the_clean_run_commit_and_tree(self):
        write(self.bep, bep_text(summary("//pkg:broken", "FAILED"),
                                 summary("//pkg:good")))
        self.start().finish(3, self.bep)
        with open(self.repo / ".review/premerge_failure.json",
                  encoding="utf-8") as source:
            record = json.load(source)
        self.assertEqual(record["targets"], ["//pkg:broken"])
        self.assertEqual(record["commit"], git(self.repo, "rev-parse", "HEAD"))
        self.assertEqual(record["tree"], self.tree())
        self.assertIs(record["marker"], True)
        self.assertEqual(record["status"], 3)
        self.assertIsNone(self.record())

    def test_a_target_that_fails_to_build_is_named_without_a_summary(self):
        failed = {"id": {"targetCompleted": {"label": "//pkg:lib"}},
                  "completed": {}}
        ok = {"id": {"targetCompleted": {"label": "//pkg:fine"}},
              "completed": {"success": True}}
        write(self.bep, bep_text(skipped("//pkg:skip"), ok, failed))
        self.start().finish(1, self.bep)
        with open(self.repo / ".review/premerge_failure.json",
                  encoding="utf-8") as source:
            self.assertEqual(json.load(source)["targets"], ["//pkg:lib"])

    def test_infrastructure_or_malformed_events_do_not_blame_a_test(self):
        for text in (bep_text(summary("//pkg:test", "REMOTE_FAILURE")),
                     "not json", bep_text(summary("//pkg:test", "PASSED"))):
            with self.subTest(text=text):
                write(self.bep, text)
                self.start().finish(1, self.bep)
                with open(self.repo / ".review/premerge_failure.json",
                          encoding="utf-8") as source:
                    self.assertEqual(json.load(source)["targets"], [])

    def test_only_a_build_or_test_failure_status_names_targets(self):
        # docs/rules/process/fail-no-answer.md: bazel exits 8 when interrupted
        # and 128+signal when killed; a BEP that shows a failed target before
        # such an exit is the run's interruption, not that target's failure
        # (fail-no-answer.md).
        write(self.bep, bep_text(summary("//pkg:broken", "FAILED")))
        for status in (8, 36, 143):
            with self.subTest(status=status):
                self.start().finish(status, self.bep)
                with open(self.repo / ".review/premerge_failure.json",
                          encoding="utf-8") as source:
                    record = json.load(source)
                self.assertEqual(record["targets"], [])
                self.assertEqual(record["status"], status)

    def test_failure_on_a_moved_commit_is_not_authoritative(self):
        write(self.bep, bep_text(summary("//pkg:broken", "FAILED")))
        run = self.start()
        git(self.repo, "commit", "--quiet", "--allow-empty", "-m", "1.2: moved")
        run.finish(3, self.bep)
        self.assertFalse((self.repo / ".review/premerge_failure.json").exists())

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


CI_YML = (pathlib.Path(__file__).resolve().parents[2] / ".github" /
          "workflows" / "ci.yml")
FILTER_LCOV = (pathlib.Path(__file__).resolve().parents[2] / ".github" /
               "ci" / "filter_lcov.sh")
COVERAGE_MD = (pathlib.Path(__file__).resolve().parents[2] / "docs" /
               "coverage.md")

# What bazel coverage leaves in _coverage_report.dat: our code, and records
# that .github/ci/filter_lcov.sh (the awk of coverage.sh) drops: a file
# outside dcfs/, bench/ and tools/, and one that measured no line (LF:0).
RAW_REPORT = """TN:
SF:tools/a.cc
DA:1,1
DA:2,%(second)s
BRDA:2,0,0,%(second)s
BRDA:2,0,1,1
LF:2
LH:%(lh)s
BRF:2
BRH:%(brh)s
end_of_record
SF:third_party/x/x.cc
DA:1,1
LF:1
LH:1
end_of_record
SF:tools/script.sh
LF:0
LH:0
end_of_record
"""
COVERED = RAW_REPORT % {"second": 1, "lh": 2, "brh": 2}
UNCOVERED = RAW_REPORT % {"second": 0, "lh": 1, "brh": 1}
A_TEST = "//tools:a_test"
BUILD_FILE = 'cc_test(name = "a_test", srcs = ["a.cc"])\n'
LCOV_OF_A = {"tools/a.cc": {"LF": 2, "LH": 2, "BRF": 2, "BRH": 2}}


class FakeBazel:
    """The Bazel the coverage step talks to, as the callable
    `bazel(args, capture) -> (status, output)` of Run.cover: it answers
    `info`, writes the combined report for `coverage`, and for the
    diff-coverage check runs the real tool over the lane."""

    def __init__(self, case):
        self.case = case
        self.calls = []
        self.output_path = case.root / "out"
        self.report = COVERED
        self.coverage_status = 0
        self.during_coverage = None
        self.check_args = None
        self.check_output = None
        self.info_status = 0

    def __call__(self, args, capture):
        self.calls.append((list(args), capture))
        verb = args[0]
        if verb == "info":
            if self.info_status:
                return self.info_status, ""
            return 0, "%s\n" % self.output_path
        if verb == "coverage":
            if self.during_coverage:
                self.during_coverage()
            if self.report is not None:
                write(self.output_path / "_coverage" /
                      "_coverage_report.dat", self.report)
            return self.coverage_status, ""
        if verb == "run":
            return self.check(args)
        raise AssertionError("unexpected bazel command: %r" % (args,))

    def check(self, args):
        """`bazel run //tools/diff_coverage:check -- ARGS`: the real tool in
        the lane, as `bazel run` starts it (BUILD_WORKSPACE_DIRECTORY), whose
        exit status is the program's."""
        self.check_args = args[args.index("--") + 1:]
        if self.check_output is not None:
            return self.check_output
        out = io.StringIO()
        status = diff_coverage_run.main(
            self.check_args,
            {**os.environ, "BUILD_WORKSPACE_DIRECTORY": str(self.case.repo)},
            out)
        return status, out.getvalue()

    def verbs(self):
        return [args[0] for args, _ in self.calls]


class CoverageCase(RepoCase):
    """A lane with a commit of C++ on top of main (origin/main), the
    exemption table the check reads, and a fake Bazel."""

    def setUp(self):
        super().setUp()
        self.bazel = FakeBazel(self)
        self.affected_calls = []
        self.environ = {}

    def affected(self, changed):
        self.affected_calls.append(list(changed))
        return [A_TEST]

    def commit_cc(self, name="tools/a.cc", text="int a;\nint b;\n"):
        write(self.repo / "docs" / "coverage.md", COVERAGE_MD.read_text(
            encoding="utf-8"))
        write(self.repo / ".github" / "ci" / "filter_lcov.sh",
              FILTER_LCOV.read_text(encoding="utf-8"))
        write(self.repo / name, text)
        write(self.repo / "tools" / "BUILD.bazel", BUILD_FILE)
        git(self.repo, "add", "-A")
        git(self.repo, "commit", "-q", "-m", "1.2: work")

    def commit_py(self):
        write(self.repo / "tools" / "x.py", "x = 1\n")
        git(self.repo, "add", "-A")
        git(self.repo, "commit", "-q", "-m", "1.2: python")

    def start(self):
        return premerge.Run(str(self.repo), self.dashboard, now=lambda: NOW,
                            environ=self.environ)

    def cover(self):
        run = self.start()
        run.finish(0, self.bep)
        return run.cover(self.bazel, self.affected)

    def part(self):
        record = self.written()
        self.assertIn("coverage", record)
        return record["coverage"]

    def events_of(self, trace):
        with open(trace, encoding="utf-8") as f:
            return [json.loads(line) for line in f]


class CoverageNoCppTest(CoverageCase):

    def test_a_change_without_cpp_records_zero_lines_and_runs_nothing(self):
        self.commit_py()

        part, message = self.cover()

        self.assertEqual(self.bazel.calls, [])
        self.assertEqual(self.affected_calls, [])
        self.assertEqual(self.part(), part)
        self.assertEqual(
            {k: part[k] for k in ("verdict", "changed_lines", "changed_cc",
                                  "tests", "marker", "tree", "base")},
            {"verdict": "none", "changed_lines": 0, "changed_cc": [],
             "tests": [], "marker": True, "tree": self.tree(),
             "base": git(self.repo, "rev-parse", "origin/main")})
        self.assertIn("0 changed lines", message)
        self.assertEqual(self.written()["marker"], True)

    def test_docs_shell_and_formal_changes_are_no_cpp(self):
        for name in ("docs/x.md", "tools/x.sh", "formal/x.tla", "BUILD.bazel",
                     "third_party/x/y.cc", "test/qemu/a.cc", "tools/x.py"):
            with self.subTest(name=name):
                git(self.repo, "reset", "-q", "--hard", "origin/main")
                write(self.repo / name, "x\n")
                git(self.repo, "add", "-A")
                git(self.repo, "commit", "-q", "-m", "1.2: work")
                part, _ = self.cover()
                self.assertEqual(
                    (part["verdict"], part["changed_cc"]), ("none", []))

    def test_cpp_under_dcfs_bench_and_tools_is_the_changed_cpp(self):
        for name in ("dcfs/a.cc", "dcfs/a.h", "bench/a.cc", "tools/a.h",
                     "tools/agents/a_test.cc"):
            with self.subTest(name=name):
                git(self.repo, "reset", "-q", "--hard", "origin/main")
                self.commit_cc(name)
                self.bazel = FakeBazel(self)
                part, _ = self.cover()
                self.assertEqual(part["changed_cc"], [name])
                self.assertNotEqual(part["verdict"], "none")

    def test_a_deleted_cc_file_is_not_changed_cpp(self):
        self.commit_cc()
        git(self.repo, "push", "-q", "origin", "HEAD:main")
        git(self.repo, "rm", "-q", "tools/a.cc")
        git(self.repo, "commit", "-q", "-m", "1.3: remove")

        part, _ = self.cover()

        self.assertEqual((part["verdict"], part["changed_cc"]), ("none", []))

    def test_the_part_is_one_write_and_the_record_keeps_the_presubmit(self):
        self.commit_py()
        writes = []
        real = premerge.write_record

        def spy(directory, record):
            writes.append(dict(record))
            return real(directory, record)

        run = self.start()
        run.finish(0, self.bep)
        with mock.patch.object(premerge, "write_record", spy):
            run.cover(self.bazel, self.affected)

        self.assertEqual([w["coverage"]["marker"] for w in writes], [True])
        self.assertEqual(
            {k: self.written()[k] for k in ("listed", "executed", "marker")},
            {"listed": 3, "executed": 3, "marker": True})
        self.assertIsNone(premerge.problem(self.written(), self.tree()))


class CoverageRunTest(CoverageCase):

    def test_the_affected_tests_run_under_the_ci_flags_and_the_tool_decides(
            self):
        self.commit_cc()

        part, message = self.cover()

        self.assertEqual(self.affected_calls, [["tools/a.cc"]])
        self.assertEqual(self.bazel.verbs(),
                         ["info", "coverage", "run"])
        coverage = self.bazel.calls[1][0]
        self.assertEqual(
            coverage, premerge.COVERAGE_ARGS + ["--", A_TEST])
        for flag in ("--config=presubmit", "--keep_going",
                     "--skip_incompatible_explicit_targets"):
            self.assertIn(flag, coverage)
        self.assertNotIn("--nocache_test_results", coverage)
        self.assertNotIn("--instrumentation_filter", " ".join(coverage))
        self.assertEqual(part["verdict"], "ok")
        self.assertEqual(part["tool_exit"], 0)
        self.assertEqual(part["changed_lines"], 2)
        self.assertEqual(
            part["tool_last_line"],
            "diff_coverage: ok: 2 changed lines checked, none uncovered")
        self.assertEqual(part["tests"], [A_TEST])
        self.assertEqual(part["changed_cc"], ["tools/a.cc"])
        self.assertEqual(part["no_record"], [])
        self.assertEqual(part["lcov"], LCOV_OF_A)
        self.assertEqual(part["policy"], "run")
        self.assertIs(part["marker"], True)
        self.assertIn("ok: 2 changed lines", message)

    def test_the_tool_gets_the_report_where_bazel_wrote_it_and_the_base(self):
        self.commit_cc()

        self.cover()

        base = git(self.repo, "rev-parse", "origin/main")
        self.assertEqual(self.bazel.check_args, [
            "--base=" + base, "--lcov=" + str(
                self.bazel.output_path / "_coverage" /
                "_coverage_report.dat")])

    def test_the_part_counts_the_report_cut_as_coverage_sh_cuts_it(self):
        self.commit_cc()

        part, _ = self.cover()

        # The awk of coverage.sh: third_party and the LF:0 record are gone.
        self.assertEqual(part["lcov"], LCOV_OF_A)
        self.assertEqual(list(part["lcov"]), ["tools/a.cc"])

    def test_no_report_is_an_empty_one_for_the_check(self):
        self.commit_cc()
        self.bazel.report = None

        self.cover()

        self.assertEqual(self.bazel.check_args[1], "--lcov=" + os.devnull)

    def test_the_check_is_the_ci_binary_with_the_ci_arguments(self):
        self.commit_cc()
        self.cover()

        check = self.bazel.calls[2][0]
        self.assertEqual(check[:3], premerge.CHECK_ARGS)
        ci = CI_YML.read_text(encoding="utf-8")
        self.assertIn("bazel " + " ".join(premerge.CHECK_ARGS), ci)
        self.assertIn("--base=", ci)
        self.assertIn("--lcov=", ci)

    def test_the_step_leaves_the_source_tree_byte_identical(self):
        # The check's inputs used to go to the gitignored
        # tools/diff_coverage/input/ of the tree they are evidence for; a
        # session that may not write there could not run the step.
        self.commit_cc()
        write(self.repo / ".gitignore",
              "bazel-*\n/tools/diff_coverage/input/\n/scratch/\n")
        write(self.repo / "scratch" / "ignored.txt", "kept\n")
        git(self.repo, "add", "-A")
        git(self.repo, "commit", "-q", "-m", "1.2: ignore")
        before = tree_snapshot(self.repo)

        part, _ = self.cover()

        self.assertEqual(part["verdict"], "ok")
        self.assertEqual(tree_snapshot(self.repo), before)

    def test_an_uncovered_changed_line_is_refused_with_the_tools_last_line(
            self):
        self.commit_cc()
        self.bazel.report = UNCOVERED

        part, message = self.cover()

        self.assertEqual(part["verdict"], "uncovered")
        self.assertEqual(part["tool_exit"], 1)
        self.assertTrue(part["tool_last_line"].startswith(
            "diff_coverage: FAIL: "), part["tool_last_line"])
        self.assertEqual(part["no_record"], [])
        self.assertIn("tools/a.cc:2: line has no hit", message)
        self.assertIs(part["marker"], True)

    def test_an_uncovered_verdict_names_the_check_as_the_failing_target(self):
        # docs/rules/process/fail-no-answer.md: bazel exits 0, the gate exits 1
        # on the verdict: without a failure record the queue could neither split
        # nor eject.
        self.commit_cc()
        self.bazel.report = UNCOVERED

        part, _ = self.cover()

        self.assertEqual(part["verdict"], "uncovered")
        with open(self.repo / ".review/premerge_failure.json",
                  encoding="utf-8") as source:
            record = json.load(source)
        self.assertEqual(record["targets"], ["//tools/diff_coverage:check"])
        self.assertEqual(record["status"], 1)
        self.assertEqual(record["commit"], git(self.repo, "rev-parse", "HEAD"))
        self.assertEqual(record["tree"], self.tree())
        self.assertIs(record["marker"], True)

    def test_a_covered_change_leaves_no_failure_record(self):
        self.commit_cc()

        part, _ = self.cover()

        self.assertEqual(part["verdict"], "ok")
        self.assertFalse((self.repo / ".review/premerge_failure.json").exists())

    def test_a_changed_cc_with_no_record_in_the_report_is_named(self):
        self.commit_cc()
        self.bazel.report = RAW_REPORT.replace("SF:tools/a.cc",
                                               "SF:tools/other.cc") % {
            "second": 1, "lh": 2, "brh": 2}

        part, _ = self.cover()

        self.assertEqual(part["verdict"], "uncovered")
        self.assertEqual(part["no_record"], ["tools/a.cc"])
        self.assertEqual(part["lcov"], {})

    def test_a_listed_missing_record_is_no_finding(self):
        self.commit_cc()
        self.bazel.report = None
        write(self.repo / "docs" / "coverage.md",
              COVERAGE_MD.read_text(encoding="utf-8").rstrip("\n").replace(
                  "|---|---|---|\n", "|---|---|---|\n| tools/a.cc | "
                  "(no coverage record) | a main no test runs |\n", 1)
              + "\n")
        git(self.repo, "add", "-A")
        git(self.repo, "commit", "-q", "-m", "1.3: listed")

        part, _ = self.cover()

        self.assertEqual((part["verdict"], part["no_record"]), ("ok", []))

    def test_no_test_reads_the_change_so_the_tool_runs_on_an_empty_report(
            self):
        self.commit_cc()
        self.affected = lambda changed: []

        part, _ = self.cover()

        self.assertEqual(self.bazel.verbs(), ["info", "run"])
        self.assertEqual(part["tests"], [])
        self.assertEqual(part["verdict"], "uncovered")
        self.assertEqual(part["no_record"], ["tools/a.cc"])

    def test_a_stale_report_of_an_earlier_run_is_never_read(self):
        # bazel coverage that found no test leaves the report of the run
        # before it. That would be an answer for another tree.
        self.commit_cc()
        write(self.bazel.output_path / "_coverage" / "_coverage_report.dat",
              COVERED)
        self.bazel.report = None
        self.bazel.coverage_status = 4

        part, _ = self.cover()

        self.assertEqual(part["verdict"], "uncovered")
        self.assertEqual(part["no_record"], ["tools/a.cc"])

    def test_a_failing_coverage_run_is_an_error_and_the_tool_is_not_run(self):
        self.commit_cc()
        self.bazel.coverage_status = 3

        part, message = self.cover()

        self.assertEqual(part["verdict"], "error")
        self.assertIn("exited with status 3", part["reason"])
        self.assertNotIn("test", self.bazel.verbs()[2:])
        self.assertIn("exited with status 3", message)
        self.assertIs(part["marker"], True)

    def test_a_tool_error_is_an_error_not_a_pass(self):
        self.commit_cc()
        (self.repo / "docs" / "coverage.md").unlink()
        git(self.repo, "add", "-A")
        git(self.repo, "commit", "-q", "-m", "1.3: no table")

        part, _ = self.cover()

        self.assertEqual(part["verdict"], "error")
        self.assertEqual(part["tool_exit"], 2)
        self.assertIn("coverage.md", part["tool_last_line"])

    def test_a_bazel_that_cannot_say_where_its_output_is_an_error(self):
        self.commit_cc()
        self.bazel.info_status = 1

        part, _ = self.cover()

        self.assertEqual(part["verdict"], "error")
        self.assertIn("bazel info output_path exited with status 1",
                      part["reason"])
        self.assertNotIn("coverage", self.bazel.verbs())

    def test_a_filter_that_fails_or_is_not_in_the_tree_is_an_error(self):
        self.commit_cc()
        for script in ("exit 3\n", None):
            with self.subTest(script=script):
                path = self.repo / ".github" / "ci" / "filter_lcov.sh"
                if script is None:
                    git(self.repo, "rm", "-q", "-f", str(path))
                else:
                    write(path, script)
                    git(self.repo, "add", "-A")
                git(self.repo, "commit", "-q", "-m", "1.3: filter")
                self.bazel = FakeBazel(self)

                part, _ = self.cover()

                self.assertEqual(part["verdict"], "error")
                self.assertIn(premerge.FILTER_SCRIPT, part["reason"])
                self.assertNotIn("test", self.bazel.verbs())

    def test_a_diff_that_cannot_be_made_is_an_error(self):
        self.commit_cc()
        for command in (("git", "diff", "--no-such-flag"),
                        ("/nonexistent/git",)):
            with self.subTest(command=command):
                with mock.patch.object(diff_coverage_run, "DIFF_COMMAND",
                                       command):
                    part, _ = self.cover()
                self.assertEqual(part["verdict"], "error")
                self.assertIn("git diff", part["reason"])

    def test_a_head_that_moved_during_the_run_is_an_error(self):
        self.commit_cc()
        self.bazel.during_coverage = lambda: git(
            self.repo, "commit", "-q", "--allow-empty", "-m", "1.3: moved")

        part, _ = self.cover()

        self.assertEqual(part["verdict"], "error")
        self.assertIn("HEAD moved", part["reason"])

    def test_a_git_that_fails_at_the_end_of_the_run_is_an_error(self):
        self.commit_cc()

        def breaks():
            patch = mock.patch.object(
                premerge, "tree_state",
                side_effect=premerge.GitFailure("git went away"))
            patch.start()
            self.addCleanup(patch.stop)

        self.bazel.during_coverage = breaks

        part, _ = self.cover()

        self.assertEqual(part["verdict"], "error")
        self.assertIn("at the end of the coverage run", part["reason"])
        self.assertIn("git went away", part["reason"])

    def test_a_verdict_line_with_no_count_of_lines_is_not_read_as_ok(self):
        self.commit_cc()
        self.bazel.check_output = (0, "diff_coverage: ok: all good\n")

        part, _ = self.cover()

        self.assertEqual((part["verdict"], part["tool_exit"]), ("error", 2))
        self.assertIn("no count of changed lines", part["reason"])

    def test_a_check_with_no_tool_line_is_an_error_with_bazels_status(self):
        self.commit_cc()
        self.bazel.check_output = (1, "ERROR: build failed\n")

        part, _ = self.cover()

        self.assertEqual((part["verdict"], part["tool_exit"]), ("error", 2))
        self.assertIn("Bazel status 1", part["reason"])
        self.assertIsNone(part["tool_last_line"])

    def test_the_test_graph_failing_is_an_error(self):
        self.commit_cc()

        def broken(changed):
            raise premerge.CoverageError("no test graph")

        self.affected = broken
        part, _ = self.cover()

        self.assertEqual(part["verdict"], "error")
        self.assertIn("no test graph", part["reason"])

    def test_a_tree_the_run_changed_is_an_error(self):
        self.commit_cc()
        self.bazel.during_coverage = lambda: write(
            self.repo / "made.txt", "x\n")

        part, _ = self.cover()

        self.assertEqual(part["verdict"], "error")
        self.assertIn("not clean", part["reason"])

    def test_no_main_to_diff_against_is_an_error(self):
        # `origin` has no main: nothing says what main's tip is, and the
        # lane's own origin/main is not an answer in its place.
        self.commit_cc()
        git(self.origin, "update-ref", "-d", "refs/heads/main")

        part, _ = self.cover()

        self.assertEqual(part["verdict"], "error")
        self.assertIsNone(part["base"])
        self.assertIn("origin", part["reason"])
        self.assertIn("main", part["reason"])
        self.assertEqual(self.bazel.calls, [])
        # merge_lane names the reason, not an unreadable part.
        problem = premerge.coverage_problem(
            self.written(), self.tree(), ["tools/a.cc"], UNREACHED_BASE)
        self.assertEqual(problem.reason, "coverage_error")
        self.assertIn("origin", str(problem))

    def test_an_origin_that_cannot_be_reached_is_an_error(self):
        self.commit_cc()
        # The lane's origin/main stays, as in a clone whose origin is gone.
        for setup in (("remote", "set-url", "origin",
                       str(self.root / "gone.git")),
                      ("config", "--remove-section", "remote.origin")):
            with self.subTest(setup=setup):
                git(self.repo, *setup)

                part, _ = self.cover()

                self.assertEqual((part["verdict"], part["base"]),
                                 ("error", None))
                self.assertIn("origin", part["reason"])
                self.assertEqual(self.bazel.calls, [])

    def test_the_base_is_the_merge_base_and_can_be_named(self):
        self.commit_cc()
        base = git(self.repo, "rev-parse", "origin/main")
        # main moves on: the base is the fork.
        self.main_moves()

        part, _ = self.cover()
        self.assertEqual(part["base"], base)

        # A name is a test's override: it is read as it is, and `origin` is
        # not asked.
        git(self.repo, "branch", "named", base)
        self.environ[premerge.BASE_ENV] = "named"
        git(self.origin, "update-ref", "-d", "refs/heads/main")
        part, _ = self.cover()
        self.assertEqual(part["base"], base)

    def test_a_lane_whose_origin_main_is_stale_measures_from_main_now(self):
        # The lane took main's new commit by path and rebased on it; its
        # origin/main is still the old one. The change that will land is
        # merge-base(main, tip)..tip, main being main's tip now.
        self.commit_cc()
        old = git(self.repo, "rev-parse", "origin/main")
        new = self.main_moves("tools/later.cc")
        self.rebase_on_main_without_fetching_the_ref(new)
        self.assertEqual(git(self.repo, "rev-parse", "origin/main"), old)

        part, _ = self.cover()

        self.assertEqual(part["base"], new)
        self.assertEqual(part["changed_cc"], ["tools/a.cc"])
        self.assertEqual(part["verdict"], "ok")
        # Asking made the lane's origin/main current.
        self.assertEqual(git(self.repo, "rev-parse", "origin/main"), new)

    def test_the_base_is_main_now_whatever_the_stale_ref_says(self):
        # A stale origin/main that is not an ancestor of main's tip: the
        # ref is taken from `origin` even if that is no fast-forward of it.
        self.commit_cc()
        git(self.repo, "update-ref", "refs/remotes/origin/main", "HEAD")
        new = self.main_moves()
        self.rebase_on_main_without_fetching_the_ref(new)

        part, _ = self.cover()

        self.assertEqual(part["base"], new)

    def test_a_run_killed_in_the_middle_leaves_a_part_without_its_marker(
            self):
        self.commit_cc()

        def killed():
            raise KeyboardInterrupt

        self.bazel.during_coverage = killed
        with self.assertRaises(KeyboardInterrupt):
            self.cover()

        part = self.part()
        self.assertIs(part["marker"], False)
        self.assertEqual(part["verdict"], "error")
        self.assertIsNone(premerge.coverage_problem(
            self.written(), self.tree(), [], UNREACHED_BASE))
        problem = premerge.coverage_problem(
            self.written(), self.tree(), ["tools/a.cc"], UNREACHED_BASE)
        self.assertEqual(problem.reason, "coverage_missing")

    def test_the_part_is_traced_at_each_write(self):
        self.commit_cc()
        trace = self.root / "evidence.jsonl"
        self.environ[premerge.TRACE_ENV] = str(trace)

        self.cover()

        self.assertEqual(
            [(e["ev"], e["marker"], e.get("coverage"),
              e.get("coverage_marker")) for e in self.events_of(trace)],
            [("record", False, None, None), ("record", True, None, None),
             ("record", True, "error", False),
             ("record", True, "ok", True)])


class CoveragePolicyTest(CoverageCase):
    """The policy switch: DCFS_COVERAGE_POLICY, `run` (the default) or
    `defer`, for changed core dcfs/ files, whose tests take about 34 minutes
    (the cost note). russ decides which is the policy."""

    def test_run_is_the_default_and_runs_a_core_change(self):
        self.commit_cc("dcfs/core.cc")

        part, _ = self.cover()

        self.assertEqual(part["policy"], "run")
        self.assertEqual(self.bazel.verbs(), ["info", "coverage", "run"])
        self.assertEqual(premerge.DEFAULT_POLICY, "run")

    def test_defer_records_deferred_for_a_core_change_and_runs_nothing(self):
        self.commit_cc("dcfs/core.cc")
        self.environ[premerge.POLICY_ENV] = "defer"

        part, message = self.cover()

        self.assertEqual(self.bazel.calls, [])
        self.assertEqual(self.affected_calls, [])
        self.assertEqual(part["verdict"], "deferred")
        self.assertEqual(part["policy"], "defer")
        self.assertIn("dcfs/core.cc", part["reason"])
        self.assertIs(part["marker"], True)
        self.assertEqual(part["changed_cc"], ["dcfs/core.cc"])
        self.assertIn("deferred", message)

    def test_defer_still_runs_a_change_that_is_not_core(self):
        for name in ("tools/a.cc", "bench/a.cc", "dcfs/a_test.cc",
                     "dcfs/testonly/a.cc"):
            with self.subTest(name=name):
                git(self.repo, "reset", "-q", "--hard", "origin/main")
                self.commit_cc(name)
                self.bazel = FakeBazel(self)
                self.bazel.report = COVERED.replace("tools/a.cc", name)
                self.environ[premerge.POLICY_ENV] = "defer"
                part, _ = self.cover()
                self.assertEqual(part["verdict"], "ok")
                self.assertIn("coverage", self.bazel.verbs())

    def test_a_policy_that_is_neither_is_an_error_not_a_default(self):
        self.commit_cc("dcfs/core.cc")
        for value in ("skip", "", "RUN", "defer "):
            with self.subTest(value=value):
                self.environ[premerge.POLICY_ENV] = value
                part, _ = self.cover()
                self.assertEqual(part["verdict"], "error")
                self.assertIn(premerge.POLICY_ENV, part["reason"])
                self.assertEqual(self.bazel.calls, [])


class CoverageProblemTest(unittest.TestCase):
    """premerge.coverage_problem: what merge_lane asks of the part, for a
    merge that changes C++ (docs/rules/process/fail-no-answer.md)."""

    def part(self, **changes):
        return dict({
            "version": premerge.COVERAGE_VERSION, "marker": True,
            "tree": "T", "tip": "C", "base": "B", "changed_cc": ["a.cc"],
            "changed_lines": 3, "verdict": "ok", "tool_exit": 0,
            "tool_last_line": "diff_coverage: ok: 3 changed lines checked, "
            "none uncovered", "no_record": [], "tests": ["//x:t"],
            "lcov": {}, "policy": "run", "reason": None}, **changes)

    def record(self, **changes):
        return {"tree": "T", "coverage": self.part(**changes)}

    def reason(self, record, changed=("tools/a.cc",), expected="B"):
        record = dict(record)
        if "coverage" in record and isinstance(record["coverage"], dict) \
                and record["coverage"].get("changed_cc") == ["a.cc"]:
            record["coverage"]["changed_cc"] = ["tools/a.cc"]
        why = premerge.coverage_problem(
            record, "T", list(changed), expected)
        return getattr(why, "reason", None) if why else None

    def test_a_good_part_has_no_problem(self):
        self.assertIsNone(self.reason(self.record()))

    def test_a_merge_without_cpp_needs_no_part(self):
        self.assertIsNone(premerge.coverage_problem(
            {"tree": "T"}, "T", [], "OTHER"))
        self.assertIsNone(premerge.coverage_problem(
            {"tree": "T", "coverage": "junk"}, "T", [], "OTHER"))

    def test_the_new_shapes_are_shapes(self):
        for shape in ("uncovered", "no_lcov_record", "coverage_stale",
                      "coverage_stale_base", "coverage_missing",
                      "coverage_deferred", "coverage_error"):
            self.assertIn(shape, premerge.SHAPES)

    def test_no_part_is_missing(self):
        for record in ({"tree": "T"}, {"tree": "T", "coverage": None},
                       {"tree": "T", "coverage": "ok"},
                       {"tree": "T", "coverage": [1]}):
            with self.subTest(record=record):
                self.assertEqual(self.reason(record), "coverage_missing")

    def test_a_part_without_its_marker_is_missing(self):
        for marker in (False, None, "yes", 1):
            with self.subTest(marker=marker):
                self.assertEqual(
                    self.reason(self.record(marker=marker)),
                    "coverage_missing")

    def test_a_part_of_another_version_or_unparseable_is_missing(self):
        for changes in ({"version": 0}, {"version": None},
                        {"version": True}, {"version": 1.0},
                        {"verdict": "great"}, {"verdict": None},
                        {"changed_cc": "a.cc"}, {"changed_cc": [1]},
                        {"no_record": "a.cc"}, {"changed_lines": -1},
                        {"changed_lines": True}, {"tool_exit": "0"},
                        {"base": None}, {"tree": None},
                        # a verdict its fields do not bear out
                        {"verdict": "ok", "tool_exit": 1},
                        {"verdict": "uncovered", "tool_exit": 0},
                        {"verdict": "none"}):
            with self.subTest(changes=changes):
                self.assertEqual(
                    self.reason(self.record(**changes)), "coverage_missing")

    def test_each_shape_of_a_part_that_is_no_answer(self):
        cases = [
            (self.record(verdict="uncovered", tool_exit=1), "uncovered"),
            (self.record(verdict="uncovered", tool_exit=1,
                         no_record=["tools/a.cc"]), "no_lcov_record"),
            (self.record(no_record=["tools/a.cc"]), "no_lcov_record"),
            (self.record(verdict="error", tool_exit=2), "coverage_error"),
            (self.record(verdict="error", tool_exit=None),
             "coverage_error"),
            # No merge base: no range was measured, the reason is the error's.
            (self.record(verdict="error", tool_exit=None, base=None,
                         reason="no merge base"), "coverage_error"),
            (self.record(verdict="deferred", tool_exit=None,
                         reason="defer"), "coverage_deferred"),
        ]
        for record, shape in cases:
            with self.subTest(shape=shape, record=record):
                self.assertEqual(self.reason(record), shape)

    def test_a_part_of_another_tree_or_files_is_stale(self):
        self.assertEqual(self.reason(self.record(tree="OTHER")),
                         "coverage_stale")
        # The merge changes a C++ file the part never saw.
        self.assertEqual(
            self.reason(self.record(),
                        changed=("tools/a.cc", "tools/b.cc")),
            "coverage_stale")

    def test_a_part_of_another_range_is_stale_base(self):
        # Equality with the merge base: before it (a wider range), after it
        # or another commit are all another change than the one that lands.
        for base in ("A", "C", "b", "B ", "", "not a commit"):
            with self.subTest(base=base):
                self.assertEqual(
                    self.reason(self.record(base=base)),
                    "coverage_stale_base")
        self.assertIsNone(self.reason(self.record(base="B")))
        # The expected base is the argument, not "B" by habit.
        self.assertEqual(self.reason(self.record(), expected="C"),
                         "coverage_stale_base")

    def test_a_stale_base_message_names_both_bases_and_the_rule(self):
        why = premerge.coverage_problem(
            self.record(base="a" * 40), "T", ["a.cc"], "b" * 40)
        self.assertEqual(why.reason, "coverage_stale_base")
        self.assertIn("a" * 12, why)
        self.assertIn("b" * 12, why)
        self.assertIn(FAIL_NO_ANSWER, why)
        self.assertIn("`coverage_stale_base`", why)

    def test_the_part_is_stale_before_it_is_anything_else(self):
        self.assertEqual(
            self.reason(self.record(tree="OTHER", verdict="uncovered",
                                    tool_exit=1)), "coverage_stale")

    def test_the_message_names_the_rule_the_shape_and_the_part(self):
        why = premerge.coverage_problem(
            self.record(verdict="uncovered", tool_exit=1,
                        tool_last_line="diff_coverage: FAIL: 3 uncovered"),
            "T", ["a.cc"], "B")
        self.assertIn(FAIL_NO_ANSWER, why)
        self.assertIn("`uncovered`", why)
        self.assertIn("diff_coverage: FAIL: 3 uncovered", why)

    def test_the_deferred_message_says_it_is_not_available_yet(self):
        why = premerge.coverage_problem(
            self.record(verdict="deferred", tool_exit=None, reason="r"),
            "T", ["a.cc"], "B")
        self.assertIn("deferred coverage is not available yet", why)

    def test_the_cpp_files_checked_are_the_checks(self):
        # premerge.is_code is diff_coverage_check's `checked` over its
        # default prefixes: one rule, not two.
        names = ["dcfs/a.cc", "dcfs/a.h", "bench/a.cc", "tools/a.h",
                 "tools/a.py", "docs/a.cc", "third_party/a.cc", "a.cc",
                 "tools/a.cc.orig", "test/qemu/a.cc", "dcfs/a_test.cc"]
        for name in names:
            with self.subTest(name=name):
                self.assertEqual(
                    premerge.is_code(name),
                    diff_coverage_check.checked(
                        name, diff_coverage_check.DEFAULT_PREFIXES))


GRAPH_XML = """<query version="2">
 <rule class="cc_library" name="//tools:a_lib">
  <rule-input name="//tools:a.cc"/></rule>
 <rule class="cc_test" name="//tools:a_test">
  <string name="size" value="small"/><rule-input name="//tools:a_lib"/></rule>
 <rule class="cc_test" name="//tools:b_test">
  <rule-input name="//tools:b.cc"/></rule>
 <rule class="cc_test" name="//tools:big_test">
  <string name="size" value="large"/><rule-input name="//tools:a_lib"/></rule>
 <rule class="cc_test" name="//tools:manual_test">
  <list name="tags"><string value="manual"/></list>
  <rule-input name="//tools:a_lib"/></rule>
</query>
"""
GRAPH_LIST = ("//tools:a_test //tools:b_test //tools:big_test "
              "//tools:manual_test\n")


class AffectedTest(RepoCase):
    """The affected tests are merge_lane's own TestGraph.tests_reading over
    the genquery outputs, so that the gate and the merge cannot disagree."""

    def setUp(self):
        super().setUp()
        self.bin = self.root / "bin-dir"
        write(self.bin / "tools" / "test_graph", GRAPH_XML)
        write(self.bin / "tools" / "test_list", GRAPH_LIST)
        write(self.repo / "tools" / "BUILD.bazel", BUILD_FILE)
        write(self.repo / "tools" / "a.cc", "int a;\n")
        git(self.repo, "add", "-A")
        git(self.repo, "commit", "-q", "-m", "1.2: work")
        self.calls = []
        self.fail = None

    def bazel(self, args, capture):
        self.calls.append(list(args))
        if self.fail == args[0]:
            return 2, "boom\n"
        if args[0] == "info":
            return 0, "%s\n" % self.bin
        return 0, ""

    def test_the_tests_of_the_presubmit_tier_that_read_the_files(self):
        got = bazel_gate.affected_tests(
            self.bazel, str(self.repo), ["tools/a.cc"])

        # big_test is large and manual_test is manual: presubmit runs neither.
        self.assertEqual(got, [A_TEST])
        self.assertEqual(self.calls, [
            ["build", "//tools:test_graph", "//tools:test_list"],
            ["info", "bazel-bin"]])

    def test_it_is_merge_lanes_function_over_the_same_data(self):
        graph = merge_lane.TestGraph.load(
            str(self.bin / "tools" / "test_graph"),
            str(self.bin / "tools" / "test_list"))
        labels = [merge_lane.label_of(
            str(self.repo), "tools/a.cc", "HEAD", {})]
        expected = [t for t in graph.tests_reading(labels)
                    if t in graph.presubmit_tests()]

        self.assertEqual(bazel_gate.affected_tests(
            self.bazel, str(self.repo), ["tools/a.cc"]), expected)
        self.assertEqual(expected, [A_TEST])

    def test_a_file_no_test_reads_has_no_tests(self):
        write(self.repo / "tools" / "c.cc", "int c;\n")
        git(self.repo, "add", "-A")
        git(self.repo, "commit", "-q", "-m", "1.3: c")

        self.assertEqual(bazel_gate.affected_tests(
            self.bazel, str(self.repo), ["tools/c.cc"]), [])

    def test_a_failing_build_or_info_is_an_error_not_no_tests(self):
        for verb in ("build", "info"):
            with self.subTest(verb=verb):
                self.fail = verb
                with self.assertRaises(premerge.CoverageError) as caught:
                    bazel_gate.affected_tests(
                        self.bazel, str(self.repo), ["tools/a.cc"])
                self.assertIn("status 2", str(caught.exception))

    def test_a_graph_that_cannot_be_read_is_an_error(self):
        (self.bin / "tools" / "test_list").unlink()

        with self.assertRaises(premerge.CoverageError):
            bazel_gate.affected_tests(
                self.bazel, str(self.repo), ["tools/a.cc"])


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
    """bazel_gate.py as a process, over a lock directory of the test's own."""

    def setUp(self):
        super().setUp()
        self.fake = self.root / "bin" / "bazel"
        write(self.fake, FAKE_BAZEL)
        self.fake.chmod(self.fake.stat().st_mode | stat.S_IXUSR)
        self.args_file = self.root / "args"

    def run_gate(self, args, status=0, dirty=None, trace=None):
        environ = {k: v for k, v in os.environ.items()
                   if not k.startswith("DCFS_")}
        environ.update(
            DCFS_DASHBOARD_DIR=self.dashboard, FAKE_ARGS=str(self.args_file),
            FAKE_BEP=self.bep, FAKE_STATUS=str(status))
        if dirty:
            environ["FAKE_DIRTY"] = str(dirty)
        if trace:
            environ[TRACE_ENV] = str(trace)
        # The gate has no switch to turn it off, so the test gives it a lock
        # directory of its own: the units of the host are not the test's.
        script = textwrap.dedent("""
            import sys
            sys.path.insert(0, %r)
            import pathlib, bazel_gate
            sys.exit(bazel_gate.main(sys.argv[1:],
                                     pathlib.Path(%r)))
            """) % (str(GATE.parent), str(self.root / "slots"))
        command = [sys.executable, "-I", "-c", script]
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

    def test_a_failing_run_exits_with_bazels_status_and_records_nothing(self):
        done = self.run_gate(PREMERGE, status=3)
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
        done = self.run_gate(PREMERGE, trace=trace)

        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual(premerge.TRACE_ENV, TRACE_ENV)
        events = self.events(trace)
        # The presubmit record in two writes, then the diff-coverage
        # part of a change with no C++: one write, nothing ran.
        self.assertEqual(
            [(e["ev"], e["marker"], e.get("coverage"),
              e.get("coverage_marker")) for e in events],
            [("record", False, None, None),
             ("record", True, None, None),
             ("record", True, "none", True)])
        for event in events:
            self.assertEqual(
                {k: event.get(k) for k in ("tree", "listed", "executed")},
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
            with self.subTest(args=args):
                done = self.run_gate(args)
                self.assertEqual(done.returncode, 0, done.stderr)
                self.assertIsNone(self.record())
                self.assertFalse(
                    [a for a in self.seen_args()
                     if a.startswith("--build_event")])
                self.assertNotIn("premerge", done.stderr)


FAKE_BAZEL_PY = """import json, os, shutil, sys
args = sys.argv[1:]
with open(os.environ["FAKE_LOG"], "a") as f:
    f.write(json.dumps(args) + "\\n")
# The marker of the gate's claim, as each client sees it.
with open(os.environ["FAKE_LOG"] + ".claim", "a") as f:
    f.write(os.environ.get("DCFS_GATE_CLAIM", "unset") + "\\n")
i = 0
while i < len(args) and args[i].startswith("--"):
    i += 1
verb, rest = args[i], args[i + 1:]
block = os.environ.get("FAKE_BLOCK")
if block and (block == verb or (
        block == "presubmit" and "--config=presubmit" in rest)):
    # A client that says it is ready, then waits for a signal. The signals
    # are blocked from before the line, and taken by sigwait, so that one sent
    # at once is neither lost between a check for signals and a blocking call
    # (as signal.pause would lose it) nor kills the client. (The hooked gate
    # starts a client with the signal blocked already: a mask survives exec.)
    import signal
    mask = [signal.SIGINT, signal.SIGTERM, signal.SIGHUP, signal.SIGQUIT]
    signal.pthread_sigmask(signal.SIG_BLOCK, mask)
    # The gate reads the stdout of a `run` (the check's output), so that
    # client says what it does on stderr.
    fd = 2 if verb == "run" else 1
    os.write(fd, ("ready %s\\n" % verb).encode())
    if os.environ.get("FAKE_WAIT_STDIN"):
        # Waits for the gate to close its stdin, which it does after it sent
        # what it had queued for this client, so that a signal that was not
        # delivered fails the test (status 8) instead of hanging it.
        os.read(0, 1)
        got = signal.sigtimedwait(mask, 0)
        got = got.si_signo if got else None
    else:
        got = signal.sigwait(mask)
    if got:
        os.write(fd, ("got %d\\n" % got).encode())
        sys.exit(7)
    sys.exit(8)
if verb == "info":
    print({"output_path": os.environ["FAKE_OUT"],
           "bazel-bin": os.environ["FAKE_BIN"]}[rest[0]])
    sys.exit(0)
if verb == "build":
    sys.exit(0)
if verb == "coverage":
    os.makedirs(os.environ["FAKE_OUT"] + "/_coverage", exist_ok=True)
    shutil.copy(os.environ["FAKE_REPORT"],
                os.environ["FAKE_OUT"] + "/_coverage/_coverage_report.dat")
    sys.exit(0)
if verb == "test" and "--config=presubmit" in rest:
    for a in rest:
        if a.startswith("--build_event_json_file="):
            shutil.copy(os.environ["FAKE_BEP"], a.split("=", 1)[1])
    sys.exit(int(os.environ.get("FAKE_STATUS", "0")))
if verb == "run":
    sys.path[:0] = json.loads(os.environ["FAKE_PATH"])
    import diff_coverage_run
    os.environ["BUILD_WORKSPACE_DIRECTORY"] = os.getcwd()
    sys.exit(diff_coverage_run.main(rest[rest.index("--") + 1:]))
sys.exit(9)
"""


# bazel_gate.main with one call of the pre-merge step wrapped to raise the
# signal HOOK_SIGNAL in the gate's own process right before it runs, so that
# the signal comes at a point that is certain to be where the test says,
# whatever the machine's speed: HOOK_AT is `finish` (premerge.Run.finish, right
# after the presubmit client exited), `graph` (merge_lane.TestGraph.load, after
# the second and before the third client of the coverage step) or `popen`
# (right after the Popen of the `bazel build` client returned, inside spawn).
HOOKED_GATE = """
import os, pathlib, signal, subprocess, sys
sys.path.insert(0, %(lib)r)
import bazel_gate, merge_lane, premerge
signum, at = int(os.environ["HOOK_SIGNAL"]), os.environ["HOOK_AT"]

def before(owner, name):
    real = getattr(owner, name)
    def hooked(*args, **kwargs):
        signal.raise_signal(signum)
        return real(*args, **kwargs)
    setattr(owner, name, hooked)

class SignalledPopen(subprocess.Popen):
    def __init__(self, command, *args, **kwargs):
        later = "build" in command
        if later:
            # The client has the signal blocked until its handlers are in
            # (a mask survives exec), and its stdin is a pipe that the gate's
            # communicate() closes after it sent what was queued.
            kwargs.update(stdin=subprocess.PIPE, preexec_fn=lambda:
                          signal.pthread_sigmask(signal.SIG_BLOCK, [signum]))
        super().__init__(command, *args, **kwargs)
        if later:
            signal.raise_signal(signum)

if at == "finish":
    before(premerge.Run, "finish")
elif at == "graph":
    before(merge_lane.TestGraph, "load")
else:
    subprocess.Popen = SignalledPopen
sys.exit(bazel_gate.main(sys.argv[1:], pathlib.Path(%(slots)r)))
"""

# A git that signals its parent, the gate, when the coverage step asks for the
# merge base, and then is git.
FAKE_GIT = """#!/bin/sh
case " $* " in *" merge-base "*) kill -"$HOOK_SIGNAL" "$PPID";; esac
exec %s "$@"
"""

SIGNALS = (signal.SIGINT, signal.SIGTERM, signal.SIGHUP, signal.SIGQUIT)


class GateCoverageTest(RepoCase):
    """bazel_gate.py as a process: after the pre-merge run passes it runs the
    diff-coverage step and writes the part into the same record."""

    def setUp(self):
        super().setUp()
        self.fake = self.root / "bin" / "bazel"
        # The interpreter of the fake: a path no `#!` line holds, as the path
        # of sys.executable is under Bazel on CI (python_script.py).
        self.python = python_script.long_interpreter(self.root / "python")
        python_script.write_python_script(
            self.fake, FAKE_BAZEL_PY, python=self.python)
        self.log = self.root / "log"
        self.report = self.root / "report.dat"
        write(self.report, COVERED)
        self.bin = self.root / "bin-dir"
        write(self.bin / "tools" / "test_graph", GRAPH_XML)
        write(self.bin / "tools" / "test_list", GRAPH_LIST)

    def commit(self, name):
        write(self.repo / "docs" / "coverage.md",
              COVERAGE_MD.read_text(encoding="utf-8"))
        write(self.repo / ".github" / "ci" / "filter_lcov.sh",
              FILTER_LCOV.read_text(encoding="utf-8"))
        write(self.repo / "tools" / "BUILD.bazel", BUILD_FILE)
        write(self.repo / name, "int a;\nint b;\n")
        git(self.repo, "add", "-A")
        git(self.repo, "commit", "-q", "-m", "1.2: work")

    def invocation(self, status=0, environ=None, hook=None):
        """(argv, environment) of the gate over the fake Bazel, with a lock
        directory of the test's own; `hook` is (HOOK_AT, signal number) for
        HOOKED_GATE, which then runs the gate in place of the plain main."""
        env = {k: v for k, v in os.environ.items()
               if not k.startswith("DCFS_")}
        env.update(
            DCFS_DASHBOARD_DIR=self.dashboard, FAKE_LOG=str(self.log),
            FAKE_BEP=self.bep, FAKE_STATUS=str(status),
            FAKE_OUT=str(self.root / "out"), FAKE_BIN=str(self.bin),
            FAKE_REPORT=str(self.report),
            FAKE_PATH=json.dumps([p for p in sys.path if p]))
        env.update(environ or {})
        if hook:
            env.update(HOOK_AT=hook[0], HOOK_SIGNAL=str(hook[1]))
        script = (HOOKED_GATE if hook else textwrap.dedent("""
            import sys
            sys.path.insert(0, %(lib)r)
            import pathlib, bazel_gate
            sys.exit(bazel_gate.main(sys.argv[1:],
                                     pathlib.Path(%(slots)r)))
            """)) % {"lib": str(GATE.parent),
                     "slots": str(self.root / "slots")}
        command = [sys.executable, "-I", "-c", script]
        return command + [str(self.fake), "--output_base=" +
                          str(self.root / "base")] + PREMERGE, env

    def run_gate(self, status=0, environ=None, hook=None):
        argv, env = self.invocation(status, environ, hook)
        return subprocess.run(
            argv, cwd=self.repo, check=False, capture_output=True, text=True,
            env=env)

    def part(self):
        record = self.written()
        self.assertIn("coverage", record)
        return record["coverage"]

    def calls(self):
        if not self.log.exists():
            return []
        with open(self.log, encoding="utf-8") as f:
            return [json.loads(line) for line in f]

    def verbs(self):
        return [[a for a in call if not a.startswith("--output_base")][0]
                for call in self.calls()]

    def test_a_cpp_change_is_covered_and_recorded(self):
        self.commit("tools/a.cc")
        done = self.run_gate()

        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual(
            self.verbs(),
            ["test", "build", "info", "info", "coverage", "run"])
        for call in self.calls():
            # The startup option of the command reaches every call.
            self.assertEqual(
                call[0], "--output_base=" + str(self.root / "base"))
        coverage = self.calls()[4]
        self.assertIn(A_TEST, coverage)
        # The coverage client runs under the claim's caps.
        self.assertIn("--local_test_jobs=2", coverage)
        part = self.part()
        self.assertEqual(
            (part["verdict"], part["marker"], part["tests"], part["lcov"]),
            ("ok", True, [A_TEST], LCOV_OF_A))
        self.assertIsNone(
            premerge.coverage_problem(
                self.written(), self.tree(), ["tools/a.cc"],
                git(self.repo, "rev-parse", "origin/main")))
        self.assertIn("diff coverage: ok", done.stderr)

    def test_every_client_of_the_run_carries_the_marker_of_the_claim(self):
        # The presubmit client and the coverage step's clients all run under
        # the claim, so a gate any of them started would be refused
        # (bazel_gate_test: the marker and the refusal).
        self.commit("tools/a.cc")
        done = self.run_gate()

        self.assertEqual(done.returncode, 0, done.stderr)
        claims = pathlib.Path(str(self.log) + ".claim").read_text(
            encoding="utf-8").split()
        self.assertEqual(len(claims), len(self.calls()))
        self.assertEqual(len(set(claims)), 1)
        self.assertRegex(claims[0], r"^[0-9]+:[0-9]+$")

    def test_the_gate_leaves_the_source_tree_byte_identical(self):
        self.commit("tools/a.cc")
        before = tree_snapshot(self.repo)

        done = self.run_gate()

        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual(self.part()["verdict"], "ok")
        self.assertEqual(tree_snapshot(self.repo), before)

    def test_a_change_without_cpp_runs_nothing_for_coverage(self):
        write(self.repo / "tools" / "x.py", "x = 1\n")
        git(self.repo, "add", "-A")
        git(self.repo, "commit", "-q", "-m", "1.2: python")

        done = self.run_gate()

        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual(self.verbs(), ["test"])
        self.assertEqual(self.part()["verdict"], "none")
        self.assertIn("0 changed lines", done.stderr)

    def test_uncovered_lines_fail_the_command_and_are_printed(self):
        self.commit("tools/a.cc")
        write(self.report, UNCOVERED)

        done = self.run_gate()

        self.assertEqual(done.returncode, 1)
        self.assertEqual(self.part()["verdict"], "uncovered")
        self.assertIn("tools/a.cc:2: line has no hit", done.stderr)
        self.assertEqual(self.written()["marker"], True)

    def test_a_failing_pre_merge_run_does_no_coverage(self):
        self.commit("tools/a.cc")

        done = self.run_gate(status=3)

        self.assertEqual(done.returncode, 3)
        self.assertEqual(self.verbs(), ["test"])
        self.assertIsNone(self.record())

    def test_a_deferred_core_change_fails_the_command_with_the_reason(self):
        self.commit("dcfs/core.cc")

        done = self.run_gate(environ={premerge.POLICY_ENV: "defer"})

        self.assertEqual(done.returncode, 1)
        self.assertEqual(self.verbs(), ["test"])
        part = self.part()
        self.assertEqual((part["verdict"], part["policy"]),
                         ("deferred", "defer"))
        self.assertIn("deferred", done.stderr)

    def test_a_dirty_tree_writes_no_part_and_runs_no_coverage(self):
        self.commit("tools/a.cc")
        write(self.repo / "wip.txt", "x\n")

        done = self.run_gate()

        self.assertEqual(done.returncode, 0)
        self.assertEqual(self.verbs(), ["test"])
        self.assertIsNone(self.record())

    # The tests below are about the signals of a run with two or more Bazel
    # clients under one claim (README, bazel_gate, "Signals"). The property
    # is NoSignalDroppedBeforeNextClient of formal/gate.tla (formal/README.md,
    # "The gate model"): a signal that comes between two clients must not be
    # dropped, the next client not starting as if it had not come. The trace
    # spec does not check this path: the coverage clients write no trace lines.

    def fake_git(self, signum):
        """The environment of a gate whose `git merge-base` signals it."""
        directory = self.root / "fake-git"
        write(directory / "git", FAKE_GIT % shutil.which("git"))
        (directory / "git").chmod(0o755)
        return {"HOOK_SIGNAL": str(signum),
                "PATH": str(directory) + os.pathsep + os.environ["PATH"]}

    def assert_cancelled_before(self, done, signum, verbs):
        """The gate ended as cancelled by `signum`, and the only clients that
        ran are the `verbs`."""
        self.assertEqual(done.returncode, 128 + signum, done.stderr)
        self.assertEqual(self.verbs(), verbs)
        self.assertNotIn("diff coverage", done.stderr)

    def test_a_signal_while_the_record_is_written_cancels_the_next_client(
            self):
        # Right after the presubmit client exited (Run.finish).
        self.commit("tools/a.cc")
        for signum in SIGNALS:
            with self.subTest(signum=signum):
                self.log.unlink(missing_ok=True)
                done = self.run_gate(hook=("finish", signum))

                self.assert_cancelled_before(done, signum, ["test"])

    def test_a_signal_in_the_coverage_steps_setup_cancels_the_next_client(
            self):
        # The step asks git for the merge base before it starts any client.
        self.commit("tools/a.cc")
        for signum in SIGNALS:
            with self.subTest(signum=signum):
                self.log.unlink(missing_ok=True)
                done = self.run_gate(environ=self.fake_git(signum))

                self.assert_cancelled_before(done, signum, ["test"])

    def test_a_signal_between_two_clients_of_the_coverage_step_cancels(self):
        # After `bazel build` and `bazel info bazel-bin`, while the test graph
        # is read: the third client does not start.
        self.commit("tools/a.cc")
        for signum in SIGNALS:
            with self.subTest(signum=signum):
                self.log.unlink(missing_ok=True)
                done = self.run_gate(hook=("graph", signum))

                self.assert_cancelled_before(
                    done, signum, ["test", "build", "info"])

    def test_a_signal_while_a_later_client_starts_reaches_it(self):
        # The handler runs inside the Popen of `bazel build`, the second
        # client: `child` still names the first, which has exited.
        self.commit("tools/a.cc")

        done = self.run_gate(
            environ={"FAKE_BLOCK": "build", "FAKE_WAIT_STDIN": "1"},
            hook=("popen", signal.SIGTERM))

        # The client took the signal (status 7, its line); one the signal did
        # not reach prints only `ready build` and ends with status 8.
        self.assertEqual(done.stdout.splitlines(),
                         ["ready build", "got %d" % signal.SIGTERM])
        self.assertIn("build of the test graph exited with status 7",
                      done.stderr)

    def signal_the_client(self, block, signum):
        """Runs the gate to the client that waits at `block`, signals the
        gate and returns (its status, its stdout, its stderr)."""
        argv, env = self.invocation(environ={"FAKE_BLOCK": block})
        with subprocess.Popen(
                argv, cwd=self.repo, env=env, text=True,
                stdout=subprocess.PIPE, stderr=subprocess.PIPE) as gate:
            ready = gate.stdout.readline().strip()
            if not ready:
                # The gate ended before its client was ready.
                self.fail("no client ready: status %s, stderr %s" % (
                    gate.wait(), gate.stderr.read()))
            self.assertEqual(
                ready, "ready " + ("test" if block == "presubmit" else block))
            gate.send_signal(signum)
            out, err = gate.communicate()
        return gate.returncode, out, err

    def test_a_signal_while_the_presubmit_client_runs_reaches_it(self):
        self.commit("tools/a.cc")
        for signum in SIGNALS:
            with self.subTest(signum=signum):
                self.log.unlink(missing_ok=True)
                status, out, err = self.signal_the_client("presubmit", signum)

                self.assertEqual(out.strip(), "got %d" % signum, err)
                self.assertEqual(status, 7)
                self.assertEqual(self.verbs(), ["test"])

    def test_a_signal_while_a_coverage_client_runs_reaches_it(self):
        self.commit("tools/a.cc")
        for signum in SIGNALS:
            with self.subTest(signum=signum):
                self.log.unlink(missing_ok=True)
                status, out, err = self.signal_the_client("build", signum)

                self.assertEqual(out.strip(), "got %d" % signum, err)
                # The step ends as an error: no verdict that clears a merge.
                self.assertNotEqual(status, 0)
                self.assertEqual(self.verbs(), ["test", "build"])

    def test_the_checks_run_is_a_client_of_the_claim_not_a_script(self):
        # The step reads the check's output, so its `bazel run` is a client
        # that runs the program under the pre-merge claim; bazel_gate's
        # --script_path (a run's program let go of the claim) is for the
        # `bazel run` the gate is given. The check starts no Bazel.
        self.commit("tools/a.cc")

        done = self.run_gate()

        self.assertEqual(done.returncode, 0, done.stderr)
        calls = self.calls()
        self.assertEqual(self.verbs()[-1], "run")
        for call in calls:
            self.assertFalse(
                [a for a in call if a.startswith("--script_path")], call)
        self.assertIn("--local_test_jobs=2", calls[-1])
        self.assertIn("diff coverage: ok", done.stderr)

    def test_a_signal_while_the_checks_run_client_runs_reaches_it(self):
        # The check's `bazel run` is a client like the others (it says what it
        # does on stderr: signal_the_client reads the stdout).
        self.commit("tools/a.cc")
        for signum in SIGNALS:
            with self.subTest(signum=signum):
                self.log.unlink(missing_ok=True)
                argv, env = self.invocation(environ={"FAKE_BLOCK": "run"})
                with subprocess.Popen(
                        argv, cwd=self.repo, env=env, text=True,
                        stdout=subprocess.PIPE, stderr=subprocess.PIPE) as gate:
                    lines = []
                    for line in iter(gate.stderr.readline, ""):
                        lines.append(line.strip())
                        if lines[-1] == "ready run":
                            break
                    else:
                        self.fail("no run client ready: %s" % lines)
                    gate.send_signal(signum)
                    err = gate.stderr.read()
                    gate.wait()

                self.assertIn("got %d" % signum, err)
                self.assertNotEqual(gate.returncode, 0)
                self.assertEqual(
                    self.verbs(),
                    ["test", "build", "info", "info", "coverage", "run"])

    def test_a_signal_after_the_last_client_is_lost_as_documented(self):
        # The presubmit client failed, so no other client follows: the signal
        # finds it gone, which README, bazel_gate, documents (the model's
        # NoSignalLostWhileClientRuns), and the gate returns its status.
        self.commit("tools/a.cc")
        for signum in SIGNALS:
            with self.subTest(signum=signum):
                self.log.unlink(missing_ok=True)
                done = self.run_gate(status=3, hook=("finish", signum))

                self.assertEqual(done.returncode, 3, done.stderr)
                self.assertEqual(self.verbs(), ["test"])


if __name__ == "__main__":
    unittest.main()
