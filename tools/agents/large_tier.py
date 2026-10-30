#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The large-tier pass record (tools/agents/README.md, "The large-tier pass").

A pass of the large tier clears the count of unverified code merges
(merge_lane.py, docs/rules/process/bound-unverified-merges.md). It is evidence,
and a check of evidence that ran on nothing is no answer
(docs/rules/process/fail-no-answer.md): three passes were recorded on
2026-10-29 for a run that executed 578 small tests and no large one (F295).
So the pass is not a commit that the foreman appends to a file but the reading
of the log of the run (read_log), and problem() refuses each shape of no answer
by name, like premerge.problem for the pre-merge record. This module is stdlib
only; merge_lane.py records and checks with it.

The log is the output, stdout and stderr, of the large-tier command
(merge_lane.LARGE_TIER_COMMAND):

  test.sh: listed SIZE LABEL    one per target of the shard, written by
                                .github/ci/test.sh: Bazel's summary has
                                neither the targets the run was to test nor
                                their sizes;
  LABEL [(cached)] STATUS ...   Bazel's line for each test, "(cached)" for a
                                result taken from the cache;
  Executed X out of Y tests: Y tests pass.   Bazel's summary, the completion
                                marker: it is not there when the run was
                                killed, and it says so when a test failed.

The reading is the way premerge.count_evidence reads the build event file of
the pre-merge run, with a different source: that run has the file
(`--build_event_json_file`, the sizes of the configured tests), this one has
the log of a command that test.sh runs.
"""

import re

import premerge

LARGE_SIZES = ("large", "enormous")
SIZES = ("small", "medium") + LARGE_SIZES
# The size of a result whose label the listing does not have.
UNLISTED = "unknown"
# empty: no target was listed (PassesList of the combined merge-gate model,
# formal/mergegate_combined.tla on commit 3308282b). count_mismatch: the
# results are not the listing (PassesExec). no_marker: the run did not finish
# with every test passing (PassesMarker). no_large_result: the pass has no
# result of a large or enormous test, which is what a large-tier pass is for
# (F295). unparseable: the line is not a record this reads.
SHAPES = ("empty", "count_mismatch", "no_marker", "no_large_result",
          "unparseable")

LISTED_LINE = re.compile(
    r"^test\.sh: listed (small|medium|large|enormous) (\S+)$")
# The line Bazel prints for a test: the label, then the status, after "(cached)"
# for a cached result, as in the logs of the large-tier runs and of CI's
# `full` job: `//test/qemu:nfs_test    (cached) PASSED in 37.7s`.
RESULT_LINE = re.compile(
    r"^(@{0,2}\S*//\S+) +(\(cached\) )?([A-Z][A-Z ]*[A-Z])\b")
# "Executed 0 out of 19 tests: 19 tests pass." is a run that took all 19 from
# the cache. Any other ending (a failure, a timeout, a skip) is not this line.
SUMMARY_LINE = re.compile(
    r"^Executed (\d+) out of (\d+) tests?: (\d+) tests? pass(?:es)?\.$")
COMMIT = re.compile(r"[0-9a-f]{40}")


class Problem(premerge.Problem):
    """Why a record is no answer; `reason` is one of SHAPES."""
    shapes = SHAPES


def label_of(label):
    """The label as test.sh lists it: Bazel prints a main-repository label
    with its `@@` when it is the canonical one."""
    return label[2:] if label.startswith("@@") else label


def read_log(text):
    """What the log `text` of a large-tier run shows:

      listed     the targets the run was to test, counted by label;
      executed   the tests that passed, counted by label; a cached result is a
                 result, so "Executed 0 out of 19 tests: 19 tests pass." is
                 19;
      unmatched  the labels that are in the listing and have no result, or
                 the other way round;
      marker     Bazel's summary says that every test passed, and no line of
                 a test says otherwise;
      tests      {size: {"executed": n, "cached": m}} of the results, by the
                 size the listing gave the label (UNLISTED for a label it
                 does not have).
    """
    sizes = {}
    passed = {}
    failed = False
    marker = False
    for line in text.splitlines():
        line = line.rstrip()
        listed = LISTED_LINE.match(line)
        if listed:
            sizes[label_of(listed.group(2))] = listed.group(1)
            continue
        summary = SUMMARY_LINE.match(line)
        if summary:
            marker = summary.group(2) == summary.group(3)
            continue
        result = RESULT_LINE.match(line)
        if not result:
            continue
        if result.group(3) == "PASSED":
            passed[label_of(result.group(1))] = bool(result.group(2))
        else:
            failed = True
    counts = {}
    for label, cached in passed.items():
        entry = counts.setdefault(
            sizes.get(label, UNLISTED), {"executed": 0, "cached": 0})
        entry["cached" if cached else "executed"] += 1
    return {"listed": len(sizes), "executed": len(passed),
            "unmatched": len(set(sizes) ^ set(passed)),
            "marker": marker and not failed, "tests": counts}


def make_record(evidence, commit, date):
    """The line of the record for the run at `commit`: the evidence read from
    its log, the commit it ran at and when it was recorded."""
    return dict(evidence, commit=commit, date=date)


def problem(record):
    """Why `record` does not clear the count, as a Problem, or None when it
    does: a record of a pass, at a commit, with its completion marker, whose
    listing is not empty, whose results are the listing (a cached result is a
    result) and include a large or enormous one. Every other record is no
    answer, never a pass (docs/rules/process/fail-no-answer.md); a record of
    the older format, a commit and nothing else, has none of these fields.
    """
    if not isinstance(record, dict):
        return Problem("unparseable", "the line is not a record (a JSON "
                       "object)")
    commit = record.get("commit")
    if not isinstance(commit, str) or not COMMIT.fullmatch(commit):
        return Problem("unparseable", "its commit is %r, not a full commit "
                       "id" % (commit,))
    tests = record.get("tests")
    listed, executed = record.get("listed"), record.get("executed")
    unmatched = record.get("unmatched")
    if not isinstance(tests, dict) or not all(
            isinstance(c, dict) and premerge.is_count(c.get("executed"))
            and premerge.is_count(c.get("cached")) for c in tests.values()) \
            or not all(premerge.is_count(n)
                       for n in (listed, executed, unmatched)):
        return Problem("unparseable", "its test counts are unknown")
    if listed == 0:
        return Problem("empty", "the listing is empty: it counts no test")
    if record.get("marker") is not True:
        return Problem("no_marker", "it has no completion marker: the run "
                       "that wrote it did not end with every test passing")
    if executed != listed or unmatched:
        return Problem(
            "count_mismatch", "it has %d results for %d listed tests, and %d "
            "targets are in only one of the two" % (
                executed, listed, unmatched))
    if sum(c["executed"] + c["cached"] for c in tests.values()) != executed:
        return Problem("unparseable", "its counts of the sizes are not its "
                       "count of results")
    large = sum(tests.get(size, {}).get("executed", 0)
                + tests.get(size, {}).get("cached", 0)
                for size in LARGE_SIZES)
    if large == 0:
        return Problem(
            "no_large_result", "none of its %d results is a large or "
            "enormous test (%s): it is not the large tier" % (
                executed, ", ".join(
                    "%d %s" % (c["executed"] + c["cached"], size)
                    for size, c in sorted(tests.items()))))
    return None


def summary(record):
    """One line for the foreman: what the record counts."""
    return "%d listed, %d results (%s)" % (
        record["listed"], record["executed"], ", ".join(
            "%s %d executed %d cached" % (size, c["executed"], c["cached"])
            for size, c in sorted(record["tests"].items())))
