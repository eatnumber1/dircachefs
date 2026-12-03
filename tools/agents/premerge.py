#!/usr/bin/env python3
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The pre-merge record (tools/agents/README.md, "The pre-merge record").

The lane's pre-merge tier is `bazel test --config=presubmit //...` with no
hand-picked targets, run on the exact tree that main fast-forwards to.
bazel_gate.py recognises that command (is_premerge_command), and when it exits
0 on a clean tree it writes a record keyed by the git tree (Run); merge_lane.py
refuses a merge without a passing record for the tree it lands (problem).
The record is evidence, and a check of evidence that ran on nothing is no
answer (docs/rules/process/fail-no-answer.md): it holds the listing, the
results and a completion marker, and problem() refuses each shape of no answer
by name. For a change that has C++ it also holds the diff-coverage part
(Run.cover, which bazel_gate.py runs after the presubmit run passes), and
coverage_problem() refuses its shapes of no answer the same way. This module
is stdlib only: bazel_gate.py runs on every heavy Bazel command.
"""

import datetime
import json
import os
import re
import subprocess
import tempfile

# Where the records are: a directory of the dashboard directory, one file per
# tree. merge_lane keeps its own records there (tools/agents/merge_lane.py).
RECORD_DIR = "premerge"
# Diagnostic evidence for Reject, never a passing pre-merge record.
FAILURE_FILE = os.path.join(".review", "premerge_failure.json")
# bazel(1) "Exit Codes": 1 is a failed build and 3 failed tests, the only
# statuses that blame a target. 8 is an interrupt and 128+N a signal: the
# run's, not any target's (docs/rules/process/fail-no-answer.md).
BLAMED_STATUSES = (1, 3)
COVERAGE_TARGET = "//tools/diff_coverage:check"
# The tests the presubmit tier runs: `test:presubmit --test_size_filters=` in
# .bazelrc, which premerge_set_test checks against merge_lane.PRESUBMIT_SIZES
# (the same tuple). A configured test of another size is not in the listing.
PRESUBMIT_SIZES = ("small", "medium")
NO_ANSWER = "docs/rules/process/fail-no-answer.md"
# The file the events of the evidence check are appended to, one JSON line
# each: the lane's `record` (bazel_gate.py) and the gate's `check_accept` and
# `check_refuse` (merge_lane.py). Not DCFS_MERGE_TRACE: formal/MergeTrace.tla
# accepts only the events of formal/mergegate.tla and rejects any other.
TRACE_ENV = "DCFS_EVIDENCE_TRACE"
COMMAND = ("python3 -I tools/agents/bazel_gate.py bazel test "
           "--config=presubmit //...")

# Startup options that cannot change what is tested: where Bazel keeps its
# state and whether it uses a server. Anything else (--bazelrc, ...) can.
STARTUP_VALUED = frozenset(("--output_base", "--output_user_root"))
STARTUP_BARE = frozenset(("--batch", "--nobatch"))
# The configs that may be named. `agent` only quiets the output (.bazelrc,
# `common:agent`); `presubmit` is the tier (`test:presubmit` selects the
# small and medium tests).
TIER_CONFIG = "presubmit"
QUIET_CONFIGS = frozenset(("agent",))
# Flags that cannot narrow the set or change a verdict: what is printed, how
# many run at once, whether a failure stops the build early, and whether a
# cached result is reused (not reusing one runs more, never fewer). The
# table in tools/agents/README.md gives the reason for every other flag. Each
# flag has one spelling: in VALUED_FLAGS as `--name=value`, or in BARE_FLAGS
# as itself; premerge_test checks the sets are disjoint and the README names
# each flag as spelled here.
VALUED_FLAGS = frozenset((
    "--test_output", "--ui_event_filters", "--test_summary", "--curses",
    "--color", "--show_result", "--progress_report_interval",
    "--local_test_jobs", "--jobs", "--local_resources",
    "--cache_test_results"))
BARE_FLAGS = frozenset((
    "--noshow_progress", "--show_progress", "--keep_going", "-k",
    "--nokeep_going", "--verbose_failures", "--noverbose_failures",
    "--nocache_test_results"))
PATTERN = "//..."
BUILD_EVENT_FLAG = "--build_event_json_file"

# The diff-coverage part (Run.cover, README.md of tools/agents, "The
# pre-merge record"). The version is the part's format: a part of another one
# is not read (coverage_missing), so that a change of the format makes the
# older records re-run instead of being guessed at.
COVERAGE_VERSION = 1
# The files the check reads: diff_coverage_check.DEFAULT_PREFIXES and
# CODE_SUFFIXES (premerge_test compares them).
CODE_PREFIXES = ("dcfs/", "bench/", "tools/")
CODE_SUFFIXES = (".cc", ".h")
# The policy switch. The core of dcfs/ (every non-test C++ file under it) has
# so many tests that the coverage step took 34 minutes for one changed
# function (the cost note, "A-incr core"); everything else is cheap
# (13 to 42 s). `run` is the default: the step runs, however long. `defer`
# records `deferred` and merge_lane refuses it until the verifier that would
# own deferred coverage exists. russ decides the policy, so it is one switch.
CORE_PREFIX = "dcfs/"
POLICY_ENV = "DCFS_COVERAGE_POLICY"
POLICIES = ("run", "defer")
DEFAULT_POLICY = "run"
# The commit the lane's change is measured from: the merge base of HEAD and
# main's tip as `origin` has it now, which cover_into fetches into this ref
# (a lane's clone of main; a ref left from the last fetch is as old as that
# fetch, and a base from it is older than the one the merge needs:
# merge_lane's coverage_stale_base); or the merge base of HEAD and the ref in
# BASE_ENV, a test's override, which is read as it is and fetches nothing.
BASE_ENV = "DCFS_PREMERGE_BASE"
BASE_REMOTE = "origin"
BASE_REF = BASE_REMOTE + "/main"
# git-fetch(1): "an optional plus +, followed by the source <src>, followed by
# a colon :, followed by the destination ref <dst>"; the plus updates the ref
# whether or not it is a fast-forward, so the ref is main's tip and nothing
# older, however it came to be.
BASE_REFSPEC = "+refs/heads/main:refs/remotes/" + BASE_REF
# The awk of .github/ci/coverage.sh, in a script of its own so that both apply
# the same filter.
FILTER_SCRIPT = ".github/ci/filter_lcov.sh"
# `bazel coverage` on the affected tests: the tier (`test:presubmit`), the
# CI's `--keep_going`, and --skip_incompatible_explicit_targets, which drops
# the host-only tests that the coverage build makes incompatible: `bazel help
# coverage --long` says of it "Skip incompatible targets that are explicitly
# listed on the command line. By default, building such targets results in an
# error", which the cost note's B1 run shows.
# The test cache stays on: a rerun of an unchanged tree took 12 s.
COVERAGE_ARGS = ["coverage", "--config=presubmit", "--keep_going",
                 "--skip_incompatible_explicit_targets",
                 "--test_output=errors"]
# CI's check (ci.yml): one binary that computes the diff itself and reads the
# report where `bazel coverage` left it, so the step writes nothing into the
# tree it checks. `bazel run` returns the program's exit status.
CHECK_ARGS = ["run", "//tools/diff_coverage:check", "--"]
# https://bazel.build/run/scripts ("What exit code will I get?", for build and
# test): "3 - Build OK, but some tests failed or timed out." and "4 - Build
# successful but no tests were found even though testing was requested." A
# coverage run with every named test skipped as incompatible is the second: no
# report, and the check decides on an empty one.
NO_TESTS_STATUS = 4
# tools/diff_coverage/diff_coverage_run.py: "Exits 0 when nothing is
# uncovered, 1 when something is, 2 when no verdict can be made."
UNCOVERED_STATUS = 1
VERDICTS = ("none", "ok", "uncovered", "error", "deferred")


def is_premerge_command(args):
    """Whether Bazel's `args` (startup options, the command, its arguments)
    are exactly the pre-merge command: `test`, `--config=presubmit` and the
    one pattern `//...`, with only flags that cannot narrow the set.

    Flags are read in their `--name=value` spelling only, as bazel_gate's
    startup_end does: a value in a separate word is never guessed.
    """
    args = list(args)
    i = 0
    while i < len(args) and args[i].startswith("-"):
        name, equals, _ = args[i].partition("=")
        if not (name in STARTUP_VALUED if equals else name in STARTUP_BARE):
            return False
        i += 1
    if args[i:i + 1] != ["test"]:
        return False
    tier = 0
    patterns = []
    for arg in args[i + 1:]:
        name, equals, value = arg.partition("=")
        if name == "--config" and equals:
            if value == TIER_CONFIG:
                tier += 1
            elif value not in QUIET_CONFIGS:
                return False
        elif arg.startswith("-"):
            if not (name in VALUED_FLAGS if equals else name in BARE_FLAGS):
                return False
        else:
            patterns.append(arg)
    return tier == 1 and patterns == [PATTERN]


def step_of(branch):
    """The step a branch `step-NAME` is for (the "s" of a trace line)."""
    return branch[len("step-"):] if branch.startswith("step-") else branch


def trace(environ, event):
    """Appends `event` as one JSON line to $DCFS_EVIDENCE_TRACE, if it is set.

    One O_APPEND write per line, so that bazel_gate.py in several lanes and
    merge_lane.py do not mix their lines (open(2): with O_APPEND the offset
    is set to the end of the file before each write).
    """
    path = environ.get(TRACE_ENV)
    if not path:
        return
    line = json.dumps(event, separators=(",", ":")) + "\n"
    descriptor = os.open(
        path, os.O_WRONLY | os.O_APPEND | os.O_CREAT | os.O_CLOEXEC, 0o644)
    try:
        os.write(descriptor, line.encode("utf-8"))
    finally:
        os.close(descriptor)


def dashboard_dir(environ):
    """The dashboard directory of dashboard_lanes.Env.from_environ."""
    return environ.get("DCFS_DASHBOARD_DIR", os.path.join(
        environ.get("HOME", "/"), ".cache", "dcfs-dashboard"))


def record_path(directory, tree):
    return os.path.join(directory, RECORD_DIR, tree + ".json")


def read_record(directory, tree):
    """The record of `tree`, whatever JSON it holds; FileNotFoundError when
    there is none, ValueError when the file is not JSON and another OSError
    (a directory, permission denied) when it cannot be read."""
    with open(record_path(directory, tree), encoding="utf-8") as f:
        return json.load(f)


def write_record(directory, record):
    """Writes the record of record["tree"] whole or not at all (write_json)."""
    return write_json(record_path(directory, record["tree"]), record)


def write_json(path, value):
    """Writes `value` as JSON to `path` whole or not at all: a temporary
    file in the same directory, flushed to disk, then renamed over it
    (rename(2) replaces atomically). Makes the directory; returns `path`."""
    os.makedirs(os.path.dirname(path), exist_ok=True)
    descriptor, temporary = tempfile.mkstemp(
        dir=os.path.dirname(path), prefix=".tmp-")
    try:
        with os.fdopen(descriptor, "w", encoding="utf-8") as f:
            json.dump(value, f, indent=2, sort_keys=True)
            f.write("\n")
            f.flush()
            os.fsync(f.fileno())
        os.replace(temporary, path)
    except BaseException:
        if os.path.exists(temporary):
            os.unlink(temporary)
        raise
    return path


# empty: the listing is empty (PassesList). count_mismatch: the results are not
# the listing (PassesExec). no_marker: the run did not finish (PassesMarker).
# stale_tree: the evidence is for another tree (PassesFP). unparseable: the
# file is not a record this reads.
# The shapes of the diff-coverage part (coverage_problem): coverage_missing
# (no part, no marker or unreadable), coverage_stale (another tree, files it
# never saw), coverage_stale_base (a range that does not start at the merge
# base of main and the tip), no_lcov_record (a changed non-test .cc the report
# has no record of), uncovered (the tool exited 1), coverage_error (it, or the
# run before it, failed) and coverage_deferred.
SHAPES = ("empty", "count_mismatch", "no_marker", "stale_tree", "unparseable",
          "coverage_missing", "coverage_stale", "coverage_stale_base",
          "no_lcov_record", "uncovered", "coverage_error",
          "coverage_deferred")


class Problem(str):
    """Why a record is no answer: the text, and in `reason` the shape, one of
    SHAPES. Each stands for a part of the Check of the combined merge-gate
    model (formal/mergegate_combined.tla of commit 3308282b: PassesList,
    PassesExec, PassesMarker, PassesFP)."""

    shapes = SHAPES

    def __new__(cls, reason, why):
        assert reason in cls.shapes, reason
        problem = str.__new__(
            cls, "%s (shape `%s`: no answer, %s)" % (why, reason, NO_ANSWER))
        problem.reason = reason
        return problem


def is_count(value):
    # bool is an int in Python and True is not a count.
    return isinstance(value, int) and not isinstance(value, bool) \
        and value >= 0


def problem(record, tree):
    """Why `record` does not clear the merge of `tree`, as a Problem, or None
    when it does: a record of a pass, for this tree, with its completion
    marker, whose listing is not empty and whose results (a cached result is
    a result) are the listing. Every other record is no answer, never a pass
    (docs/rules/process/fail-no-answer.md).
    """
    if not isinstance(record, dict):
        return Problem("unparseable", "the file is not a record (a JSON "
                       "object)")
    if record.get("result") != "pass":
        return Problem("unparseable", "its result is %r, not pass" % (
            record.get("result"),))
    if record.get("tree") != tree:
        return Problem("stale_tree", "it is the record of another tree "
                       "(%s)" % (record.get("tree"),))
    if record.get("marker") is not True:
        return Problem("no_marker", "it has no completion marker: the run "
                       "that wrote it did not finish")
    tests = record.get("tests")
    listed = record.get("listed")
    executed = record.get("executed")
    if not isinstance(tests, dict) or not all(
            isinstance(c, dict) and is_count(c.get("executed"))
            and is_count(c.get("cached")) for c in tests.values()) \
            or not is_count(listed) or not is_count(executed):
        return Problem("unparseable", "its test counts are unknown")
    if listed == 0:
        return Problem("empty", "the listing is empty: it counts no test")
    if executed != listed:
        return Problem("count_mismatch", "it has %d results for %d listed "
                       "tests" % (executed, listed))
    if sum(c["executed"] + c["cached"] for c in tests.values()) != executed:
        return Problem("unparseable", "its counts of the sizes are not its "
                       "count of results")
    return None


class CoverageError(Exception):
    """The diff-coverage step could not give an answer; the message is why."""


def is_code(path):
    """Whether diff_coverage_check reads the file `path`: C++ under dcfs/,
    bench/ or tools/."""
    return path.startswith(CODE_PREFIXES) and path.endswith(CODE_SUFFIXES)


def is_core(path):
    """Whether `path` is core code, for the policy switch: non-test C++ under
    dcfs/ (a test source is `_test.cc` or under testonly/, as in
    diff_coverage_check.record_required)."""
    return (is_code(path) and path.startswith(CORE_PREFIX)
            and not path.endswith("_test.cc") and "/testonly/" not in path)


def part_defect(part):
    """Why the diff-coverage part `part` (a dict) cannot be read, or None."""
    version = part.get("version")
    if type(version) is not int or version != COVERAGE_VERSION:
        return "it is of version %r and this reads %d" % (
            version, COVERAGE_VERSION)
    verdict = part.get("verdict")
    if verdict not in VERDICTS:
        return "its verdict is %r" % (verdict,)
    for key in ("changed_cc", "no_record"):
        value = part.get(key)
        if not isinstance(value, list) or not all(
                isinstance(f, str) for f in value):
            return "its %s is not a list of files" % key
    # A part that failed before it had a merge base (merge_base()) has none.
    for key in ("tree", "base"):
        if not isinstance(part.get(key), str) and not (
                key == "base" and part.get(key) is None
                and verdict == "error"):
            return "its %s is not a commit or tree" % key
    lines = part.get("changed_lines")
    if lines is not None and not is_count(lines):
        return "its count of changed lines is no count"
    tool_exit = part.get("tool_exit")
    if tool_exit is not None and (isinstance(tool_exit, bool)
                                  or tool_exit not in (0, 1, 2)):
        return "its exit status of the tool is %r" % (tool_exit,)
    # A verdict its other fields do not bear out is not read as that verdict.
    expected = {"ok": (0,), "uncovered": (1,), "error": (None, 2),
                "deferred": (None,), "none": (None,)}[verdict]
    if tool_exit not in expected:
        return "its verdict %s does not go with exit status %r" % (
            verdict, tool_exit)
    if verdict in ("ok", "uncovered") and lines is None:
        return "its verdict %s has no count of changed lines" % verdict
    if verdict == "none" and (part["changed_cc"] or lines != 0):
        return "its verdict none does not go with changed C++ or lines"
    return None


def coverage_problem(record, tree, changed, expected_base):
    """Why the diff-coverage part of `record` does not clear a merge of `tree`
    whose changed C++ is `changed` (the files of the merge that is_code), as a
    Problem, or None when it does. A merge with no changed C++ needs no part:
    a record of the F277/F277b code is enough for it.

    `expected_base`: the commit the merge's change starts from, the merge
    base of main's tip and the tip being merged (with a fast-forward, main's
    tip). The part's range is base..tip, and only that range is the change
    that lands.

    The parts of the answer, as problem() has them: the part is there and
    finished (coverage_missing), it is for this tree and these files
    (coverage_stale) and this range (coverage_stale_base), every changed
    non-test .cc has a record in the report (no_lcov_record), and the tool
    said ok (uncovered, coverage_error, coverage_deferred). All of it is no
    answer, never a pass (docs/rules/process/fail-no-answer.md).
    """
    if not changed:
        return None
    part = record.get("coverage") if isinstance(record, dict) else None
    if not isinstance(part, dict):
        return Problem(
            "coverage_missing", "the merge changes C++ (%s) and the record "
            "has no diff-coverage part: it is of an older gate, or the run "
            "ended before the part was written" % ", ".join(changed[:3]))
    if part.get("marker") is not True:
        return Problem(
            "coverage_missing", "its diff-coverage part has no completion "
            "marker: the run that wrote it did not finish")
    defect = part_defect(part)
    if defect is not None:
        return Problem("coverage_missing",
                       "its diff-coverage part cannot be read: %s" % defect)
    if part["tree"] != tree:
        return Problem("coverage_stale", "its diff-coverage part is of "
                       "another tree (%s)" % part["tree"])
    verdict = part["verdict"]
    if verdict == "error" and part["base"] is None:
        # No range was measured: there is nothing to hold or to have seen.
        return Problem("coverage_error", "the diff-coverage step failed "
                       "(%s)" % part.get("reason"))
    if part["base"] != expected_base:
        # A base before it is a wider range (main's commits since count as
        # the lane's), one after it or another commit a narrower or other one;
        # neither is the change that lands, whatever the tree says.
        return Problem(
            "coverage_stale_base", "its diff-coverage part is of the range "
            "from %s, and the change that lands starts at %s, the merge "
            "base of main and the tip: it measured another range" % (
                part["base"][:12], expected_base[:12]))
    unseen = sorted(set(changed) - set(part["changed_cc"]))
    if unseen:
        return Problem(
            "coverage_stale", "its diff-coverage part never saw %s, which "
            "the merge changes" % ", ".join(unseen))
    if part["no_record"]:
        return Problem(
            "no_lcov_record", "the coverage report has no record of the "
            "changed non-test .cc file(s) %s: no test that ran links them, "
            "so none of their lines ran (list one in docs/coverage.md under "
            "`(no coverage record)` if it is a main that no test runs)" %
            ", ".join(part["no_record"]))
    last = part.get("tool_last_line")
    if verdict == "uncovered":
        return Problem("uncovered", "changed lines or branches have no hit: "
                       "%s" % last)
    if verdict == "error":
        return Problem("coverage_error", "the diff-coverage step failed "
                       "(%s)" % (part.get("reason") or last))
    if verdict == "deferred":
        return Problem(
            "coverage_deferred", "its diff-coverage was deferred (%s), and "
            "deferred coverage is not available yet: no verifier takes it "
            "over" % part.get("reason"))
    return None


def count_evidence(path):
    """What the build event file `path` (`--build_event_json_file`) shows of
    the run, or None when it cannot be read, is no JSON or holds no event:

      listed    the tests of the presubmit tier (PRESUBMIT_SIZES) that Bazel
                configured and did not skip, counted by label;
      executed  the tests with a result, counted by label. A cached result is
                a result: Bazel prints "Executed 0 out of 19 tests: 19 tests
                pass." for a run that took all 19 from the cache, and that
                is 19 results, not none;
      skipped   the listed-size tests Bazel skipped as incompatible with the
                platform (a TargetCompleted that is aborted with reason
                SKIPPED; they get no result);
      tests     {size: {"executed": n, "cached": m}} of the results.

    A TargetConfigured event has the test's size (testSize), a TestSummary its
    total_run_count and total_num_cached, which are 0 and so left out of the
    JSON. A test whose runs were all taken from the cache is cached. All are
    in the build event protocol (build_event_stream.proto, messages
    TargetConfigured, TargetComplete and TestSummary). A test of another
    size is configured too and not run (--test_size_filters), so the listing
    is by size and not by every configured test.
    """
    sizes = {}
    skips = set()
    results = {}
    events = 0
    try:
        with open(path, encoding="utf-8") as f:
            for line in f:
                if not line.strip():
                    continue
                event = json.loads(line)
                if not isinstance(event, dict):
                    return None
                events += 1
                ident = event.get("id")
                if not isinstance(ident, dict):
                    continue
                if "targetConfigured" in ident:
                    size = event.get("configured", {}).get("testSize")
                    if size:
                        sizes[ident["targetConfigured"]["label"]] = (
                            size.lower())
                elif "targetCompleted" in ident:
                    if event.get("aborted", {}).get("reason") == "SKIPPED":
                        skips.add(ident["targetCompleted"]["label"])
                elif "testSummary" in ident:
                    body = event["testSummary"]
                    runs = int(body.get("totalRunCount", 0))
                    cached = int(body.get("totalNumCached", 0))
                    results[ident["testSummary"]["label"]] = (
                        "cached" if runs > 0 and cached >= runs
                        else "executed")
    except (OSError, ValueError, KeyError, TypeError, AttributeError):
        return None
    if not events:
        return None
    tier = {label for label, size in sizes.items()
            if size in PRESUBMIT_SIZES}
    counts = {}
    for label, kind in results.items():
        entry = counts.setdefault(
            sizes.get(label, "unknown"), {"executed": 0, "cached": 0})
        entry[kind] += 1
    return {"listed": len(tier - skips), "executed": len(results),
            "skipped": len(tier & skips), "tests": counts}


def valid_label(label):
    """Whether `label` names a Bazel target, as //package:name."""
    return isinstance(label, str) and "//" in label and ":" in label


def failed_targets(path):
    """BEP TestSummary and failed TargetComplete labels, not text scraped
    from a Bazel console log: a target that does not build (or a build that
    halts `bazel test //...` before any testSummary) is named too.

    build_event_stream.proto's TestStatus distinguishes a failing test or
    build from REMOTE_FAILURE, INCOMPLETE and TOOL_HALTED_BEFORE_TESTING.
    Those infrastructure outcomes must not eject an author (F1080).
    """
    targets = set()
    try:
        with open(path, encoding="utf-8") as source:
            for line in source:
                if not line.strip():
                    continue
                event = json.loads(line)
                built = event.get("id", {}).get("targetCompleted")
                if built is not None:
                    # TargetComplete (build_event_stream.proto) with success
                    # false: proto3 JSON omits false, so absent means failed.
                    # An aborted target is no answer about the target.
                    if ("completed" in event and "aborted" not in event
                            and not event["completed"].get("success", False)):
                        label = built.get("label")
                        if not valid_label(label):
                            return []
                        targets.add(label)
                    continue
                ident = event.get("id", {}).get("testSummary")
                if ident is None:
                    continue
                status = event.get("testSummary", {}).get("overallStatus")
                if status in ("FAILED", "TIMEOUT", "FAILED_TO_BUILD"):
                    label = ident.get("label")
                    if not valid_label(label):
                        return []
                    targets.add(label)
    except (OSError, ValueError, AttributeError, TypeError):
        return []
    return sorted(targets)


class GitFailure(Exception):
    """A git command failed, so the state of the tree is not known."""


def git(directory, *args):
    try:
        done = subprocess.run(
            ["git", "-C", directory, "--no-optional-locks", *args],
            capture_output=True, text=True, check=False)
    except OSError as error:
        raise GitFailure("git: %s" % error)
    if done.returncode != 0:
        raise GitFailure("git %s failed: %s" % (
            " ".join(args), done.stderr.strip()))
    return done.stdout.strip()


def tree_state(directory):
    """(root, HEAD, its tree, whether `git status --porcelain` is empty).

    Untracked files count as not clean; ignored ones do not (git-status(1)).
    A git failure raises GitFailure.
    """
    root = git(directory, "rev-parse", "--show-toplevel")
    return (root, git(directory, "rev-parse", "HEAD"),
            git(directory, "rev-parse", "HEAD^{tree}"),
            git(directory, "status", "--porcelain") == "")


# The tool's lines: one that names a file with no record, and every line it
# names (diff_coverage_check.main prints `file:12: line has no hit: ...`).
NO_RECORD_LINE = re.compile(
    r"^(\S+): no coverage record: \(no coverage record\)$")
FINDING_LINE = re.compile(
    r"^\S+?(?::\d+)?: (?:line has no hit|branch \S+ was never taken|"
    r"no coverage record)")


def fetch_main(cwd):
    """Takes main's tip from `origin` into BASE_REF. A fetch that fails is no
    answer (CoverageError), never the ref as the last fetch left it: that is
    the stale base this exists to end (docs/rules/process/fail-no-answer.md).
    `--no-tags`: git-fetch(1), "disables this automatic tag following"; a
    tag is not what the lane asked for."""
    try:
        git(cwd, "fetch", "--quiet", "--no-tags", BASE_REMOTE, BASE_REFSPEC)
    except GitFailure as error:
        raise CoverageError("cannot take main's tip from %s to measure the "
                            "change from (%s); name a base in %s only in a "
                            "test" % (BASE_REMOTE, error, BASE_ENV))


def merge_base(cwd, ref):
    """The merge base of HEAD and `ref`, the commit the lane's change starts
    from."""
    try:
        return git(cwd, "merge-base", "HEAD", ref)
    except GitFailure as error:
        raise CoverageError("no merge base of HEAD and %s to measure the "
                            "change from (%s); name another in %s" % (
                                ref, error, BASE_ENV))


def changed_code(cwd, base):
    """The C++ files (is_code) that base..HEAD adds or changes, sorted; one
    the range deletes has no lines to check (`git diff --diff-filter=d`:
    "these upper-case letters can be downcased to exclude")."""
    out = git(cwd, "diff", "--name-only", "--no-renames", "--diff-filter=d",
              "-z", base, "HEAD")
    return sorted(f for f in out.split("\0") if f and is_code(f))


def lcov_summary(lcov, files):
    """{file: {"LF", "LH", "BRF", "BRH"}} for the `files` that have a record
    in the lcov text (bytes): the lines and branches found and hit, as the
    report counts them."""
    summary = {}
    for block in lcov.decode("utf-8", "replace").split("end_of_record"):
        name = None
        counts = dict.fromkeys(("LF", "LH", "BRF", "BRH"), 0)
        for line in block.splitlines():
            key, _, value = line.partition(":")
            if key == "SF":
                name = value
            elif key in counts and value.isdigit():
                counts[key] = int(value)
        if name in files:
            summary[name] = counts
    return summary


def utc_now():
    return datetime.datetime.now(datetime.timezone.utc).strftime(
        "%Y-%m-%dT%H:%M:%SZ")


class Run:
    """One run of the pre-merge command, from the state of the tree before it
    to the record after it. Created right before Bazel starts; finish() when
    it has ended.
    """

    def __init__(self, cwd, dashboard, now=None, environ=None):
        self.cwd = cwd
        self.dashboard = dashboard
        self.now = now or utc_now
        self.environ = os.environ if environ is None else environ
        self.before = None
        self.why_not = None
        # The record as written (marker set), None until finish() wrote it:
        # the diff-coverage part is added to it (cover).
        self.body = None
        try:
            self.before = tree_state(cwd)
        except GitFailure as error:
            self.why_not = str(error)
            return
        root, _, _, clean = self.before
        if not os.path.exists(os.path.join(root, "MODULE.bazel")):
            self.why_not = "%s is no Bazel workspace (no MODULE.bazel)" % root
        elif not clean:
            self.why_not = ("the tree was not clean when the run started "
                            "(git status --porcelain)")
        if self.why_not is None:
            try:
                os.unlink(os.path.join(root, FAILURE_FILE))
            except FileNotFoundError:
                pass

    def write_failure(self, status, targets):
        """The failure record of this run's commit and tree, written only
        when the tree is still the clean one the run started on."""
        try:
            after = tree_state(self.cwd)
        except GitFailure:
            return
        if after[1] == self.before[1] and after[3]:
            write_json(os.path.join(self.root, FAILURE_FILE), {
                "commit": self.before[1], "tree": self.before[2],
                "status": status, "targets": targets, "marker": True})

    def finish(self, status, bep_path):
        """Writes the record if Bazel exited 0 on a tree that was clean at the
        start and at the end with HEAD unmoved; returns the line to print."""
        why_not = self.why_not
        if why_not is None and status != 0:
            # Finish: diagnostics describe only an unchanged, clean run.
            # An empty target set records no answer, overwriting any earlier
            # failure so a later infrastructure error cannot reuse its blame.
            self.write_failure(status, failed_targets(bep_path)
                               if status in BLAMED_STATUSES else [])
            why_not = "bazel exited with status %d" % status
        if why_not is None:
            try:
                after = tree_state(self.cwd)
            except GitFailure as error:
                why_not = "git failed at the end of the run: %s" % error
            else:
                if after[1] != self.before[1]:
                    why_not = "HEAD moved during the run (%s to %s)" % (
                        self.before[1][:12], after[1][:12])
                elif not after[3]:
                    why_not = ("the tree was not clean at the end of the "
                               "run: the run changed it")
        if why_not is not None:
            return "no premerge record: %s" % why_not
        _, head, tree, _ = self.before
        evidence = count_evidence(bep_path)
        body = {"tree": tree, "commit": head, "result": "pass",
                "date": self.now(), "command": COMMAND, "marker": False,
                "tests": evidence["tests"] if evidence is not None
                else "unknown"}
        if evidence is not None:
            body.update(listed=evidence["listed"],
                        executed=evidence["executed"],
                        skipped=evidence["skipped"])
        # The marker is the second write, after Bazel's exit and the parse of
        # its summary: a run killed between the two leaves a record without
        # it, which problem() refuses. `record` stands for the lane's run in
        # the combined merge-gate model (formal/mergegate_combined.tla on
        # commit 3308282b): Fresh when the marker is set and the listing is
        # the results, RunBad(m, "empty") for an empty listing and
        # RunBad(m, "nomarker") for the event with marker false. A count that
        # left out cached results would be RunBad(m, "cachedzero"); this one
        # counts them. One event per write, so a trace shows the kill.
        write_record(self.dashboard, body)
        self.trace_record(body)
        path = write_record(self.dashboard, dict(body, marker=True))
        self.trace_record(dict(body, marker=True))
        self.body = dict(body, marker=True)
        return "premerge record written: %s (tree %s, %s)" % (
            path, tree[:12], "test counts unknown, merge_lane will refuse it"
            if evidence is None else "%d listed, %d results (%s)" % (
                evidence["listed"], evidence["executed"], ", ".join(
                    "%s %d executed %d cached" % (
                        size, c["executed"], c["cached"])
                    for size, c in sorted(evidence["tests"].items()))))

    def trace_record(self, body, part=None):
        """The `record` event of one write; `part` is the diff-coverage part
        that write carried, whose verdict and marker the event adds."""
        if not self.environ.get(TRACE_ENV):
            return
        try:
            branch = git(self.cwd, "symbolic-ref", "--short", "-q", "HEAD")
        except GitFailure:
            branch = ""
        trace(self.environ, {
            "s": step_of(branch), "ev": "record", "tree": body["tree"],
            "listed": body.get("listed"), "executed": body.get("executed"),
            "marker": body["marker"],
            "coverage": part["verdict"] if part else None,
            "coverage_marker": part["marker"] if part else None})

    @property
    def recorded(self):
        """Whether finish() wrote a record, which cover() adds to."""
        return self.body is not None

    @property
    def root(self):
        return self.before[0]

    def write_part(self, part):
        """One write of the record with the diff-coverage part `part`, and its
        trace event. The write is whole or not at all, as the record is."""
        part = dict(part)
        write_record(self.dashboard, dict(self.body, coverage=part))
        self.trace_record(self.body, part)

    def cover(self, bazel, affected):
        """The diff-coverage part of the record: CI's check on the lane's
        change, run on the tests that read it. Returns (part, message), or
        None when finish() wrote no record.

        `bazel(args, capture)` runs Bazel with the startup options and the
        resource caps of the pre-merge run and returns (exit status, text of
        stdout, plus stderr for `test`); `affected(files)` returns the tests
        that read the changed C++ files (bazel_gate.affected_tests).

        One of five things, by `verdict`: `none` (no C++ changed since the
        base: nothing is run, cost 0), `deferred` (the policy switch, for
        core code), `ok`, `uncovered` or `error` (the tool's, or the run's
        before it). Nothing is a pass but ok and none
        (docs/rules/process/fail-no-answer.md). The part has its own
        completion marker, set in the last write: a run killed in between
        leaves one without it, which coverage_problem refuses.
        """
        if self.body is None:
            return None
        _, head, tree, _ = self.before
        part = {
            "version": COVERAGE_VERSION, "marker": False, "tree": tree,
            "tip": head, "base": None, "changed_cc": [],
            "changed_lines": None, "verdict": "error", "tool_exit": None,
            "tool_last_line": None, "no_record": [], "tests": [], "lcov": {},
            "policy": None, "reason": None}
        findings = []
        try:
            self.cover_into(part, findings, bazel, affected)
        except (CoverageError, GitFailure) as error:
            part.update(verdict="error", reason=str(error))
        part["marker"] = True
        self.write_part(part)
        if part["verdict"] == "uncovered":
            # bazel_gate exits 1 on this verdict although Bazel exited 0:
            # name the check, or the queue can neither split nor eject.
            self.write_failure(1, [COVERAGE_TARGET])
        return part, self.cover_message(part, findings)

    def cover_into(self, part, findings, bazel, affected):
        """Fills `part` (a CoverageError is why it cannot); `findings` gets
        the lines of the tool that name a changed line."""
        root, head = self.before[0], self.before[1]
        environ = self.environ
        named = environ.get(BASE_ENV)
        if not named:
            fetch_main(root)
        base = merge_base(root, named or BASE_REF)
        part["base"] = base
        changed = changed_code(root, base)
        part["changed_cc"] = changed
        if not changed:
            part.update(verdict="none", changed_lines=0)
            return
        policy = environ.get(POLICY_ENV, DEFAULT_POLICY)
        part["policy"] = policy
        if policy not in POLICIES:
            raise CoverageError("%s is %r: it is %s" % (
                POLICY_ENV, policy, " or ".join(POLICIES)))
        core = [f for f in changed if is_core(f)]
        if policy == "defer" and core:
            part.update(verdict="deferred", reason=(
                "%s=defer and the merge changes core code (%s)" % (
                    POLICY_ENV, ", ".join(core[:3]))))
            return
        # Past here a run can be killed: the part is on disk with no marker.
        self.write_part(part)
        tests = affected(changed)
        part["tests"] = tests
        report = self.combined_report(bazel)
        if tests:
            status, _ = bazel(COVERAGE_ARGS + ["--"] + tests, False)
            if status not in (0, NO_TESTS_STATUS):
                raise CoverageError(
                    "bazel coverage exited with status %d" % status)
        lcov = self.filtered_report(report)
        status, text = self.run_check(bazel, report, lcov, base)
        lines = text.splitlines()
        tool = [line for line in lines if line.startswith("diff_coverage:")]
        last = tool[-1] if tool else None
        part["tool_last_line"] = last
        if status == 0 and last and last.startswith("diff_coverage: ok:"):
            part["tool_exit"], part["verdict"] = 0, "ok"
        elif status == UNCOVERED_STATUS and last and last.startswith(
                "diff_coverage: FAIL:"):
            part["tool_exit"], part["verdict"] = 1, "uncovered"
        else:
            part["tool_exit"], part["verdict"] = 2, "error"
            part["reason"] = ("the check ended with Bazel status %d and no "
                              "verdict line" % status if last is None else
                              "the check failed: %s" % last)
        counted = re.search(r"(\d+) changed lines", last or "")
        part["changed_lines"] = int(counted.group(1)) if counted else None
        part["no_record"] = [m.group(1) for m in (
            NO_RECORD_LINE.match(line) for line in lines) if m]
        part["lcov"] = lcov_summary(lcov, set(changed))
        findings.extend(line for line in lines if FINDING_LINE.match(line))
        if part["verdict"] != "error" and part["changed_lines"] is None:
            part.update(verdict="error", tool_exit=2, reason=(
                "the check's last line has no count of changed lines: %s" %
                last))
        try:
            after = tree_state(root)
        except GitFailure as error:
            raise CoverageError("git failed at the end of the coverage "
                                "run: %s" % error)
        if after[1] != head:
            raise CoverageError("HEAD moved during the coverage run")
        if not after[3]:
            raise CoverageError("the tree was not clean at the end of the "
                                "coverage run: the run changed it")

    def combined_report(self, bazel):
        """The path of the combined report `bazel coverage` writes, with any
        report of an earlier run removed: a run that found no test leaves the
        old file, which is an answer for another tree."""
        status, out = bazel(["info", "output_path"], True)
        if status != 0 or not out.strip():
            raise CoverageError(
                "bazel info output_path exited with status %d" % status)
        report = os.path.join(out.strip(), "_coverage",
                              "_coverage_report.dat")
        try:
            os.unlink(report)
        except FileNotFoundError:
            pass
        return report

    def filtered_report(self, report):
        """The report cut by the filter of coverage.sh, as bytes; empty when
        no report was written (no test ran)."""
        try:
            if os.path.getsize(report) == 0:
                return b""
        except FileNotFoundError:
            return b""
        script = os.path.join(self.root, FILTER_SCRIPT)
        done = subprocess.run(["bash", script, report], capture_output=True,
                              check=False)
        if done.returncode != 0:
            raise CoverageError("%s failed: %s" % (
                FILTER_SCRIPT, done.stderr.decode("utf-8", "replace")))
        return done.stdout

    def run_check(self, bazel, report, lcov, base):
        """Runs the check on the report where `bazel coverage` wrote it and
        the commits from `base` to HEAD; it makes the diff itself and writes
        no file. `lcov` is the filtered report: empty means no test ran, and
        the check then decides on an empty report."""
        where = report if lcov else os.devnull
        return bazel(CHECK_ARGS + ["--base=" + base, "--lcov=" + where], True)

    @staticmethod
    def cover_message(part, findings):
        verdict = part["verdict"]
        if verdict == "none":
            return ("none: 0 changed lines: no C++ under dcfs/, bench/ or "
                    "tools/ changed since %s, so nothing was run" %
                    (part["base"] or "")[:12])
        if verdict == "ok":
            return "ok: %s (%d tests named)" % (
                part["tool_last_line"].split("diff_coverage: ok: ", 1)[1],
                len(part["tests"]))
        if verdict == "uncovered":
            return "FAIL: the tool found changed lines with no hit:\n%s\n%s" \
                % ("\n".join(findings), part["tool_last_line"])
        if verdict == "deferred":
            return "deferred: %s; merge_lane refuses it until deferred " \
                "coverage exists" % part["reason"]
        return "error: %s" % (part["reason"] or part["tool_last_line"])
