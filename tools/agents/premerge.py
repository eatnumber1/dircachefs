#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The pre-merge record (tools/agents/README.md, "The pre-merge record").

The lane's pre-merge tier is `bazel test --config=presubmit //...` with no
hand-picked targets, run on the exact tree that main fast-forwards to.
bazel_gate.py recognises that command (is_premerge_command), and when it exits
0 on a clean tree it writes a record keyed by the git tree (Run); merge_lane.py
refuses a code merge without a passing record for the tree it lands (problem).
This module is stdlib only: bazel_gate.py runs on every heavy Bazel command.
"""

import datetime
import json
import os
import subprocess
import tempfile

# Where the records are: a directory of the dashboard directory, one file per
# tree. merge_lane keeps its own records there (tools/agents/merge_lane.py).
RECORD_DIR = "premerge"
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


def problem(record, tree):
    """Why `record` does not clear the merge of `tree`, or None when it does:
    a record of a pass, for this tree, that counts at least one test."""
    if not isinstance(record, dict):
        return "the file is not a record (a JSON object)"
    if record.get("result") != "pass":
        return "its result is %r, not pass" % (record.get("result"),)
    if record.get("tree") != tree:
        return "it is the record of another tree (%s)" % (record.get("tree"),)
    tests = record.get("tests")
    if not isinstance(tests, dict) or not all(
            isinstance(c, dict) and isinstance(c.get("executed"), int)
            and isinstance(c.get("cached"), int) for c in tests.values()):
        return "its test counts are unknown"
    if sum(c["executed"] + c["cached"] for c in tests.values()) <= 0:
        return "it counts no test"
    return None


def count_tests(path):
    """{size: {"executed": n, "cached": m}} of the tests in the build event
    file `path` (`--build_event_json_file`), or None when it cannot be read
    or holds no test.

    A TargetConfigured event has the test's size (testSize) and a TestSummary
    its total_run_count and total_num_cached, which are 0 and so left out of
    the JSON. A test whose runs were all taken from the cache is cached. Both
    are in the build event protocol (build_event_stream.proto, messages
    TargetConfigured and TestSummary).
    """
    sizes = {}
    counts = {}
    try:
        with open(path, encoding="utf-8") as f:
            for line in f:
                if not line.strip():
                    continue
                event = json.loads(line)
                if not isinstance(event, dict):
                    return None
                ident = event.get("id")
                if not isinstance(ident, dict):
                    continue
                if "targetConfigured" in ident:
                    size = event.get("configured", {}).get("testSize")
                    if size:
                        sizes[ident["targetConfigured"]["label"]] = (
                            size.lower())
                elif "testSummary" in ident:
                    body = event["testSummary"]
                    runs = int(body.get("totalRunCount", 0))
                    cached = int(body.get("totalNumCached", 0))
                    size = sizes.get(ident["testSummary"]["label"], "unknown")
                    kind = "cached" if runs > 0 and cached >= runs else (
                        "executed")
                    entry = counts.setdefault(
                        size, {"executed": 0, "cached": 0})
                    entry[kind] += 1
    except (OSError, ValueError, KeyError, TypeError, AttributeError):
        return None
    return counts or None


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

    def __init__(self, cwd, dashboard, now=None):
        self.cwd = cwd
        self.dashboard = dashboard
        self.now = now or utc_now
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
        tests = count_tests(bep_path)
        path = write_record(self.dashboard, {
            "tree": tree, "commit": head, "result": "pass",
            "date": self.now(), "command": COMMAND,
            "tests": tests if tests is not None else "unknown"})
        return "premerge record written: %s (tree %s, %s)" % (
            path, tree[:12], "test counts unknown, merge_lane will refuse it"
            if tests is None else ", ".join(
                "%s %d executed %d cached" % (size, c["executed"], c["cached"])
                for size, c in sorted(tests.items())))
