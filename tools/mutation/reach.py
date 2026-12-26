# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Which tests saw which side of each condition of dcfs/: the input of
`mutate.py run --reach`, from the per-test lcov files of ONE `bazel
coverage` run of one tree.

A mutant that makes a condition always false can be noticed only by a test
in which the condition was true at least once, one that makes it always true
only by a test in which it was false: those tests are run first. The lists
only order the tests, so a mistake here costs time and never a verdict.

The tests are the labels the run's build event file names (never any other
coverage.dat: an output base keeps those of tests the last run did not run,
with the line numbers of another tree). A test with no usable file is
"unknown": a sharded one, one the run skipped, a file that names no dcfs/ line
that ran, or one whose lines are not those of the tree (a line past the end of
its file, or a file the tree does not have). A UML twin (`NAME_uml`) with no
file of its own takes the lines of its QEMU target `NAME`.

The JSON: {"tests": [labels with lines], "unknown": [labels], "lines":
{"dcfs/x.cc:LINE": {"true": [i], "false": [i], "ran": [i]}}} where `i` indexes
"tests". "true" and "false" are present only for a line that has branch
records; a line with several conditions lists the union of their sides.
"""

import collections
import json
import os
import sys

PREFIXES = ("bedrock/", "dcfs/", "fusewire/")
USABLE = ("PASSED", "FLAKY")
TWIN = "_uml"


def named_tests(bep_path):
    """{label: overall status} of the test summaries of the build event
    file. Nothing else of the file is kept: it holds the command line,
    and with it the key."""
    named = {}
    with open(bep_path, encoding="utf-8") as f:
        for line in f:
            try:
                event = json.loads(line)
            except ValueError:
                continue
            label = event.get("id", {}).get("testSummary", {}).get("label")
            if label:
                named[label] = event.get("testSummary", {}).get(
                    "overallStatus", "")
    return named


def coverage_path(testlogs, label):
    package, _, name = label[2:].partition(":")
    return os.path.join(testlogs, package, name, "coverage.dat")


class Mismatch(Exception):
    """A coverage file that is not of the tree."""


def read_lcov(text, line_counts):
    """{(file, line): [true, false, ran]} (true and false None when the
    line has no branch record) of the bedrock/ and dcfs/ lines of one lcov file;
    Mismatch when a line is past the end of the tree's file. A branch record
    is `BRDA:line,block,branch,count`: the even branch of a condition is its
    true side, the odd one its false side; `-` or 0 is never taken."""
    seen = {}
    path = None
    for raw in text.splitlines():
        if raw.startswith("SF:"):
            path = raw[3:] if raw[3:].startswith(PREFIXES) else None
            if path is not None and path not in line_counts:
                raise Mismatch("%s is not in the tree" % path)
        elif path is None or raw[:3] not in ("DA:", "BRD"):
            continue
        elif raw.startswith("DA:"):
            line, count = raw[3:].split(",")[:2]
            cell = entry(seen, line_counts, path, line)
            cell[2] = cell[2] or int(count) > 0
        elif raw.startswith("BRDA:"):
            line, _, branch, count = raw[5:].split(",")
            cell = entry(seen, line_counts, path, line)
            side = int(branch) % 2
            cell[side] = bool(cell[side]) or (count != "-"
                                              and int(count) > 0)
    return seen


def entry(seen, line_counts, path, line):
    n = int(line)
    if n > line_counts[path]:
        raise Mismatch("%s:%d is past the end of the file" % (path, n))
    return seen.setdefault((path, n), [None, None, False])


def lines_in(workspace, path, cache):
    if path not in cache:
        try:
            with open(os.path.join(workspace, path), "rb") as f:
                cache[path] = f.read().count(b"\n")
        except OSError:
            cache[path] = None
    return cache[path]


def build(testlogs, bep_path, workspace):
    """The reach table of the run `bep_path` names, from `testlogs`, for the
    tree in `workspace`."""
    named = named_tests(bep_path)
    counts = collections.defaultdict(int)
    per_test, unknown = {}, set()
    for label in sorted(named):
        path = coverage_path(testlogs, label)
        if named[label] not in USABLE or not os.path.isfile(path):
            unknown.add(label)
            continue
        with open(path, encoding="utf-8", errors="replace") as f:
            text = f.read()
        cache = {}
        files = {line[3:] for line in text.splitlines()
                 if line.startswith("SF:") and line[3:].startswith(PREFIXES)}
        sizes = {p: lines_in(workspace, p, cache) for p in files}
        try:
            missing = [p for p, n in sizes.items() if n is None]
            if missing:
                raise Mismatch("%s is not in the tree" % missing[0])
            seen = read_lcov(text, sizes)
        except Mismatch as e:
            print("%s: coverage.dat is not of this tree (%s): unknown" % (
                label, e), file=sys.stderr)
            unknown.add(label)
            continue
        if not any(cell[2] for cell in seen.values()):
            unknown.add(label)  # no dcfs/ line ran: a guest cut off, say
            continue
        per_test[label] = seen
    for label in sorted(unknown):  # a twin takes its target's lines
        base = label[:-len(TWIN)]
        if label.endswith(TWIN) and base in per_test:
            per_test[label] = per_test[base]
    unknown = {l for l in unknown if l not in per_test}
    tests = sorted(per_test)
    lines = {}
    for index, label in enumerate(tests):
        for (path, n), (true, false, ran) in per_test[label].items():
            cell = lines.setdefault("%s:%d" % (path, n), {"ran": []})
            if true is not None or false is not None:
                cell.setdefault("true", [])
                cell.setdefault("false", [])
            if true:
                cell["true"].append(index)
            if false:
                cell["false"].append(index)
            if ran:
                cell["ran"].append(index)
    return {"tests": tests, "unknown": sorted(unknown), "lines": lines}


def main(args):
    made = build(args.testlogs, args.bep, args.workspace)
    with open(args.out, "w", encoding="utf-8") as f:
        json.dump(made, f)
    print("reach: %d tests with lines, %d unknown, %d lines" % (
        len(made["tests"]), len(made["unknown"]), len(made["lines"])),
        file=sys.stderr)
    return 0
