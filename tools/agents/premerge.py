#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The pre-merge record (tools/agents/README.md, "The pre-merge record").

The lane's pre-merge tier is `bazel test --config=presubmit //...` with no
hand-picked targets, run on the exact tree that main fast-forwards to.
bazel_gate.py recognises that command (is_premerge_command), and when it exits
0 on a clean tree it writes a record keyed by the git tree (Run); merge_lane.py
refuses a code merge without a passing record for the tree it lands (problem).
The record is evidence, and a check of evidence that ran on nothing is no
answer (docs/rules/process/fail-no-answer.md): it holds the listing, the
results and a completion marker, and problem() refuses each shape of no answer
by name. This module is stdlib only: bazel_gate.py runs on every heavy Bazel
command.
"""

import datetime
import json
import os
import subprocess
import tempfile

# Where the records are: a directory of the dashboard directory, one file per
# tree. merge_lane keeps its own records there (tools/agents/merge_lane.py).
RECORD_DIR = "premerge"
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
    """Writes the record of record["tree"] whole or not at all: a temporary
    file in the same directory, flushed to disk, then renamed over it
    (rename(2) replaces atomically)."""
    path = record_path(directory, record["tree"])
    os.makedirs(os.path.dirname(path), exist_ok=True)
    descriptor, temporary = tempfile.mkstemp(
        dir=os.path.dirname(path), prefix=".tmp-")
    try:
        with os.fdopen(descriptor, "w", encoding="utf-8") as f:
            json.dump(record, f, indent=2, sort_keys=True)
            f.write("\n")
            f.flush()
            os.fsync(f.fileno())
        os.replace(temporary, path)
    except BaseException:
        if os.path.exists(temporary):
            os.unlink(temporary)
        raise
    return path


class Problem(str):
    """Why a record is no answer: the text, and in `reason` the shape, one of
    SHAPES. Each stands for a part of the Check of the combined merge-gate
    model (formal/mergegate_combined.tla, on step-F306-model2: PassesList,
    PassesExec, PassesMarker, PassesFP)."""

    def __new__(cls, reason, why):
        problem = str.__new__(
            cls, "%s (shape `%s`: no answer, %s)" % (why, reason, NO_ANSWER))
        problem.reason = reason
        return problem


# empty: the listing is empty (PassesList). count_mismatch: the results are not
# the listing (PassesExec). no_marker: the run did not finish (PassesMarker).
# stale_tree: the evidence is for another tree (PassesFP). unparseable: the
# file is not a record this reads.
SHAPES = ("empty", "count_mismatch", "no_marker", "stale_tree", "unparseable")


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


def count_tests(path):
    """{size: {"executed": n, "cached": m}} of the tests in the build event
    file `path`, or None when it cannot be read or holds no test."""
    evidence = count_evidence(path)
    return (evidence["tests"] or None) if evidence is not None else None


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

    def finish(self, status, bep_path):
        """Writes the record if Bazel exited 0 on a tree that was clean at the
        start and at the end with HEAD unmoved; returns the line to print."""
        why_not = self.why_not
        if why_not is None and status != 0:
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
        # step-F306-model2): Fresh when the marker is set and the listing is
        # the results, RunBad(m, "empty") for an empty listing and
        # RunBad(m, "nomarker") for the event with marker false. A count that
        # left out cached results would be RunBad(m, "cachedzero"); this one
        # counts them. One event per write, so a trace shows the kill.
        write_record(self.dashboard, body)
        self.trace_record(body)
        path = write_record(self.dashboard, dict(body, marker=True))
        self.trace_record(dict(body, marker=True))
        return "premerge record written: %s (tree %s, %s)" % (
            path, tree[:12], "test counts unknown, merge_lane will refuse it"
            if evidence is None else "%d listed, %d results (%s)" % (
                evidence["listed"], evidence["executed"], ", ".join(
                    "%s %d executed %d cached" % (
                        size, c["executed"], c["cached"])
                    for size, c in sorted(evidence["tests"].items()))))

    def trace_record(self, body):
        if not self.environ.get(TRACE_ENV):
            return
        try:
            branch = git(self.cwd, "symbolic-ref", "--short", "-q", "HEAD")
        except GitFailure:
            branch = ""
        trace(self.environ, {
            "s": step_of(branch), "ev": "record", "tree": body["tree"],
            "listed": body.get("listed"), "executed": body.get("executed"),
            "marker": body["marker"]})
