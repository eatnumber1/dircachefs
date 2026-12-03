#!/usr/bin/env python3
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Merge a lane's branch into the main checkout, fast-forward only.

    bazel run //tools/agents:merge_lane -- --lane N --branch BRANCH

It fetches BRANCH from the lane clone, fast-forwards main to it, runs the
commit subject gate over the new commits and `tools/repo_shape.py`, and
clears the lane's state in the dashboard. A branch that main has moved past
is refused, never cherry-picked: a rebase in the lane makes it a
fast-forward, and a fast-forward keeps every commit hash, which the
`.git-blame-ignore-revs` entries need. It never pushes and never squashes
(process 4a lands each slice's commits as reviewed), and never runs
test_first_tool, which stays with the orchestrator, in the lane.

It enforces the broken-main rule
(docs/rules/process/broken-main-blocks-merges.md). The record of the known-red targets on main is `red_main.json`
in the dashboard directory (DCFS_DASHBOARD_DIR), a target with its owner and
the step that fixes it:

    bazel run //tools/agents:merge_lane -- --mark-red //pkg:test \\
        --owner russ --step F9
    bazel run //tools/agents:merge_lane -- --clear-red //pkg:test
    bazel run //tools/agents:merge_lane -- --list-red

A merge is refused unless the tree of the branch's tip has a passing
pre-merge record (`bazel test --config=presubmit //...` run in the lane
through tools/agents/bazel_gate.py, which writes it; tools/agents/premerge.py,
tools/agents/README.md, "The pre-merge record"). A code merge that changes
C++ also needs the diff-coverage part of that record, taken on this tree,
which says the check found every changed line and branch covered. merge_lane
never runs the tests.

A merge is refused unless the review verdicts recorded for the tip's tree
let it merge (tools/agents/review_verdict.py, judge; a step merges after its
review, docs/rules/process/step-review.md): land judges them first, and a
direct run of merge_lane judges them too.

A merge is refused, naming the target, why and what clears it, when a red
target is among the tests the changed files reach (the data-dependency graph
of //tools:test_graph, Bazel's rdeps) or when the merge changes a global
build input (GLOBAL_INPUTS); the step that is the target's fix is exempt.
DCFS_MERGE_TRACE names a file to which it appends the events
formal/MergeTrace.tla validates.

    bazel run //tools/agents:merge_lane -- --check --lane N --branch BRANCH

runs every gate a merge runs, through the same code, and changes nothing: it
prints the verdict and every reason the merge would be refused, and exits 1
if the tree has a defect, 3 if it has no answer (docs/rules/process/
fail-no-answer.md: a dirty main checkout, an unreadable input, a red main
or untracked files in the way) and 4 if a queued member drifted after its
batch was built. Untracked files in the main checkout count as a merge sees
them: one that the branch adds a file at is a reason, and repo_shape runs
over a copy of the branch's tree with main's untracked files copied in. A
file the copy cannot read is a reason too: the check errs towards refusing.

`--check` and a merge run main's gate, never a branch's own (F218,
docs/rules/process/merge-through-merge-lane.md): they refuse unless
merge_lane.py, premerge.py and review_verdict.py, as this process loaded
them, have the content of `refs/heads/main:tools/agents/` (gate_sources,
check_gate_source; --mark-red, --clear-red and --list-red are exempt). Run
it from main's tip: land does, in the gate checkout `<lane>.gate`
(tools/agents/README.md, "land").

repo_shape.py reads the pinned Google guides, and the main checkout has no
bazel-* symlink to find them by: `bazel run` gives merge_lane their directory
as data (--pinned-file) and merge_lane hands it on as `--pinned-guides=DIR`.
A path that is not given, or holds no guide, is no answer and refuses.

The main checkout is the orchestrator's (DCFS_MAIN_REPO, default
~/Sources/dircachefs); a dirty one is refused as no answer (status 3). An exit
status of 1 (a defect of the tree), 3 (no answer) or 4 (queued member drift)
names the refusal on stderr and leaves main where it was.
"""

import argparse
import contextlib
import dataclasses
import json
import os
import shutil
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ElementTree

# python3 -I leaves the script's directory off sys.path:
# https://docs.python.org/3/using/cmdline.html#cmdoption-I
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dashboard_lanes  # noqa: E402
import premerge  # noqa: E402
import review_verdict  # noqa: E402

SUBJECT_GATE = os.path.join(".github", "ci", "commit_subjects.sh")
REPO_SHAPE = os.path.join("tools", "repo_shape.py")
# The files of the pinned Google guides that repo_shape.py reads. The owner of
# the names is tools/pinned_guides.py (GUIDES); `python3 -I` leaves tools/ off
# the path, so this is a copy, and merge_lane_data_test is the guard that it
# matches.
GUIDE_FILES = ("cppguide.html", "pyguide.md", "shellguide.md")

# The sizes `bazel test --config=presubmit` selects: premerge.PRESUBMIT_SIZES,
# which premerge_set_test checks against the `test:presubmit
# --test_size_filters=...` line of .bazelrc, where Bazel reads it.
PRESUBMIT_SIZES = premerge.PRESUBMIT_SIZES

RED_RECORD = "red_main.json"
ALTERNATES = "GIT_ALTERNATE_OBJECT_DIRECTORIES"

# The build inputs Bazel's graph does not show, as the rule lists them
# (.bazelrc, MODULE.bazel, toolchains, .github/; third_party/llvm is the
# toolchain here): `--noimplicit_deps` leaves out the toolchains, and a flag,
# the module or a CI file is no label a test reads. A change of one can change
# any test's outcome. A path is global if it is one of the files, is below one
# of the directories or is a .bzl file.
GLOBAL_FILES = frozenset([
    ".bazelrc", ".bazelversion", ".bazelignore", "MODULE.bazel",
    "MODULE.bazel.lock",
])
GLOBAL_DIRS = (".github/", "third_party/llvm/", "toolchains/")

# Files below this directory (except BUILD and .bzl files) are docs.
DOCS_DIR = "docs/"


# The directory of main's tree that has the gate's sources: the gate that
# passes a branch is main's code, never the branch's own, which could
# otherwise delete or loosen the check it must pass (MERGE_RULE).
GATE_SOURCE_DIR = "tools/agents"

# The rules a refusal of check_gate_source names.
MERGE_RULE = "docs/rules/process/merge-through-merge-lane.md"
FAIL_NO_ANSWER = "docs/rules/process/fail-no-answer.md"


class Refusal(Exception):
    """The merge did not happen, or was undone; the message says why.

    A plain Refusal is a deterministic defect of the tree or range. Its
    subclasses say what a caller may not conclude from it; see
    NO_ANSWER_STATUS and DRIFT_STATUS.
    """


class NoAnswer(Refusal):
    """The host, main or an input could not answer (docs/rules/process/
    fail-no-answer.md), or main's state refuses the merge (a red target it
    can change, untracked files in its way); the tree is neither good nor
    bad."""


class MemberDrift(Refusal):
    """A queued member's checkout moved after the batch was built:
    formal/merge_queue.tla Invalidate, never Reject."""


# `--check` exit statuses: 0 passes, 1 is a defect of the tree, and these two
# are what land.py must not blame on the tree.
NO_ANSWER_STATUS = 3
DRIFT_STATUS = 4


class Reasons(list):
    """The reasons of a check, as strings, and the kinds of Refusal they
    came from."""

    def __init__(self):
        super().__init__()
        self.kinds = set()

    def add(self, refusal):
        self.append(str(refusal))
        self.kinds.add(type(refusal))

    @staticmethod
    def of(refusal):
        """The exit status of one Refusal outside a check."""
        reasons = Reasons()
        reasons.add(refusal)
        return reasons.status()

    def status(self):
        """The exit status of a check with these reasons."""
        if not self:
            return 0
        if MemberDrift in self.kinds:
            return DRIFT_STATUS
        if NoAnswer in self.kinds:
            return NO_ANSWER_STATUS
        return 1


def run(repo, *command):
    return subprocess.run(
        command, cwd=repo, capture_output=True, text=True, check=False)


def git(repo, *args):
    """git's stdout, stripped; a Refusal that quotes git's stderr on failure."""
    result = run(repo, "git", *args)
    if result.returncode != 0:
        raise NoAnswer("git %s failed: %s" % (" ".join(args),
                                              result.stderr.strip()))
    return result.stdout.strip()


def is_ancestor(repo, ancestor, descendant):
    """Whether `ancestor` is reachable from `descendant`.

    merge-base --is-ancestor answers 1 for "no"; any other status is an error.
    """
    result = run(repo, "git", "merge-base", "--is-ancestor", ancestor,
                 descendant)
    if result.returncode not in (0, 1):
        raise NoAnswer("git merge-base failed: %s" % result.stderr.strip())
    return result.returncode == 0


def check(repo, name, *command):
    """Runs a gate in repo; a Refusal with its output if it fails."""
    result = run(repo, *command)
    if result.returncode != 0:
        raise Refusal("%s failed:\n%s" % (
            name, (result.stdout + result.stderr).strip()))


def check_premerge(env, main, lane_dir, branch, old, tip, traced=False):
    """Refuses a merge whose tip's tree has no usable pre-merge record
    (premerge.problem names the shapes of no answer). Every merge needs one
    (russ, 2026-11-01: "docs are code"). Nothing is run here: the record is
    what bazel_gate.py wrote when the lane's run passed.

    `traced`: a merge, not a check, so the decision is a trace event
    (premerge.TRACE_ENV): check_accept stands for EvValid(m) holding where
    the merge lands, check_refuse (with the shape as its reason) for
    EvValid(m) failing, after which the lane runs again (Redo(m)), in the
    combined merge-gate model (formal/mergegate_combined.tla on
    commit 3308282b).
    """
    tree = git(main, "rev-parse", tip + "^{tree}")
    record = None
    try:
        record = premerge.read_record(env.dashboard_dir, tree)
        why = premerge.problem(record, tree)
    except FileNotFoundError:
        # The tree to fast-forward to has no run: a run on an earlier tree
        # (main has moved since) is evidence for another tree.
        why = premerge.Problem("stale_tree", "there is no record of this "
                               "tree; one of an earlier tree is stale")
    except ValueError:
        why = premerge.Problem("unparseable", "its file is not JSON")
    except OSError as error:
        # A directory, permission denied: the file is there and unusable.
        why = premerge.Problem("unparseable", "its file cannot be read (%s)"
                               % error.strerror)
    if why is None:
        # The merge's own changed C++, not the record's: a part taken on a
        # larger range does not make a merge of Python need one.
        changed = [path for path, rev in changed_files(main, old, tip)
                   if rev == tip and premerge.is_code(path)]
        # The change that lands starts at the merge base of main and the
        # tip, which is `old` here (the fast-forward is checked): the part's
        # base is that commit, not what the recorder's origin/main said.
        why = premerge.coverage_problem(
            record, tree, changed, git(main, "merge-base", old, tip))
    event = {"s": step_of(branch), "tree": tree}
    if why is None:
        if traced:
            premerge.trace(env.environ, dict(event, ev="check_accept"))
        return
    if traced:
        premerge.trace(env.environ,
                       dict(event, ev="check_refuse", reason=why.reason))
    kind = (NoAnswer if why.reason in ("unparseable", "coverage_error")
            else Refusal)
    raise kind(
        "%s has no passing pre-merge record for its tree %s (%s): %s.\n"
        "Commit the work, so that the tree is clean, and run in the lane:\n"
        "  cd %s && %s >| .review/presubmit.log 2>&1\n"
        "bazel_gate.py writes the record when Bazel exits 0 on that tree, "
        "HEAD unmoved. Any other target pattern or test filter is not the "
        "pre-merge run and writes none." % (
            branch, tree[:12], premerge.record_path(env.dashboard_dir, tree),
            why, lane_dir, premerge.COMMAND))


def check_review(env, lane_dir, branch, old, tip, tables=None):
    """Refuses a merge whose tip may not merge by its review verdicts
    (review_verdict.judge), the gate land runs in its step 2, run here too so
    that a direct merge_lane run does not skip it. Judged in the lane, which
    has every commit a record names (a rebase leaves the commit the verdicts
    were carried from out of the branch main fetches), against `old`, main's
    commit that the tip fast-forwards. Unlike the pre-merge record, no trace
    event: formal/mergegate*.tla model the red-main gate and the evidence
    check, and a merge refused here never reaches either."""
    problem, _ = review_verdict.judge(lane_dir, env.dashboard_dir, tip, old,
                                      tables=tables)
    if problem is not None:
        kind = NoAnswer if premerge.NO_ANSWER in problem else Refusal
        raise kind("%s may not merge by its review verdicts: %s" % (
            branch, problem))


class TestGraph:
    """Which tests read which labels, from the genquery outputs
    //tools:test_graph (`bazel query --output=xml --noimplicit_deps` of the
    rules the tests reach) and //tools:test_list (the labels of the tests).

    Bazel builds them before `bazel run` starts the tool, as declared,
    cached inputs, so the tool runs no `bazel query` of its own
    (tools/test_graph.h is the C++ reader of the same two files).
    """

    def __init__(self, readers, tests, rules=(), attributes=None):
        self.readers = readers  # label -> the rules that list it as an input
        self.tests = tests
        self.rules = frozenset(rules)
        # rule -> (its `size` or None, its `tags`), as the XML gives them
        self.attributes = attributes or {}

    @classmethod
    def parse(cls, xml_text, test_list):
        try:
            root = ElementTree.fromstring(xml_text.encode("utf-8"))
        except ElementTree.ParseError as error:
            raise NoAnswer("the test graph is not Bazel's XML: %s" % error)
        readers = {}
        names = set()
        attributes = {}
        for rule in root.iter("rule"):
            name = rule.get("name")
            names.add(name)
            size = rule.find("string[@name='size']")
            attributes[name] = (
                size.get("value") if size is not None else None,
                [tag.get("value")
                 for tag in rule.findall("list[@name='tags']/string")])
            for rule_input in rule.findall("rule-input"):
                readers.setdefault(rule_input.get("name"), set()).add(name)
            # A test lists the files a rule generates, not the rule. The XML
            # links a generated file to its rule by the rule's <rule-output>
            # (and by the file's generating-rule): the file reads what its
            # rule reads (F234: a genrule's `tools` reached no test).
            for output in rule.findall("rule-output"):
                readers.setdefault(name, set()).add(output.get("name"))
        tests = set(test_list.split())
        missing = sorted(tests - names)
        if missing:
            raise Refusal("the test graph lacks the listed test %s" %
                          missing[0])
        return cls(readers, tests, names, attributes)

    @classmethod
    def load(cls, graph_path, list_path):
        try:
            with open(graph_path, encoding="utf-8") as f:
                xml_text = f.read()
            with open(list_path, encoding="utf-8") as f:
                test_list = f.read()
        except OSError as error:
            raise NoAnswer("cannot read the test graph: %s" % error)
        return cls.parse(xml_text, test_list)

    def tests_reading(self, labels):
        """The tests that read any of `labels`, directly or through other
        rules (`tests ^ rdeps`), sorted. A BUILD file stands for every rule
        of its package: the graph lists it only as an input of the rules that
        name it."""
        seen = set(labels)
        for label in labels:
            package, _, name = label.partition(":")
            if name in ("BUILD.bazel", "BUILD"):
                seen.update(r for r in self.rules
                            if r.partition(":")[0] == package)
        pending = list(seen)
        while pending:
            for reader in self.readers.get(pending.pop(), ()):
                if reader not in seen:
                    seen.add(reader)
                    pending.append(reader)
        return sorted(seen & self.tests)

    def size_of(self, test):
        """The test's size; a test with no `size` is medium (Bazel's
        default: https://bazel.build/reference/be/common-definitions#test.size).
        """
        return self.attributes.get(test, (None, []))[0] or "medium"

    def tags_of(self, test):
        return self.attributes.get(test, (None, []))[1]

    def presubmit_tests(self):
        """The tests `bazel test --config=presubmit //...` runs: the sizes of
        PRESUBMIT_SIZES (.bazelrc, `test:presubmit`), and no test tagged
        `manual`, which a wildcard pattern leaves out
        (https://bazel.build/run/build#specifying-build-targets)."""
        return sorted(t for t in self.tests
                      if self.size_of(t) in PRESUBMIT_SIZES
                      and "manual" not in self.tags_of(t))


def record_path(env):
    return env.path(RED_RECORD)


def red_targets(env):
    """The record: target -> {"owner": ..., "step": ...}. A record that is
    not this shape is a Refusal, never an empty record."""
    path = record_path(env)
    try:
        record = dashboard_lanes.load_json(path, {})
    except ValueError as error:
        raise NoAnswer("%s is not JSON: %s" % (path, error))
    if not isinstance(record, dict):
        raise NoAnswer("%s is not a map of targets" % path)
    for target, entry in record.items():
        for key in ("owner", "step"):
            if (not isinstance(entry, dict)
                    or not str(entry.get(key, "")).strip()):
                raise NoAnswer("%s: %s has no %s" % (path, target, key))
    return record


def write_record(env, record):
    path = record_path(env)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        f.write(json.dumps(record, indent=2, sort_keys=True) + "\n")
    os.replace(tmp, path)


def mark_red(env, target, owner, step, trace=None):
    """Records `target` as red on main, `step` (owned by `owner`) its fix."""
    owner, step = (owner or "").strip(), (step or "").strip()
    if not owner or not step:
        raise Refusal("a red target needs its owner and the step that fixes "
                      "it (--owner, --step)")
    if not target.startswith("//") or ":" not in target:
        raise Refusal("%r is not a Bazel label (//pkg:name)" % target)
    with dashboard_lanes.lock(env):
        record = red_targets(env)
        if target in record:
            raise Refusal("%s is already marked red (owner %s, step %s)" % (
                target, record[target]["owner"], record[target]["step"]))
        record[target] = {"owner": owner, "step": step}
        write_record(env, record)
    emit(trace, {"s": step, "ev": "mark", "t": target})


def clear_red(env, target, trace=None):
    """Removes `target` from the record: main is green on it again."""
    with dashboard_lanes.lock(env):
        record = red_targets(env)
        if target not in record:
            raise Refusal("%s is not marked red" % target)
        step = record.pop(target)["step"]
        write_record(env, record)
    emit(trace, {"s": step, "ev": "clear", "t": target})


def emit(trace, event):
    if trace is not None:
        trace(event)


def file_tracer(path):
    """A tracer that appends each event to `path` as one JSON line."""
    def trace(event):
        with open(path, "a", encoding="utf-8") as f:
            f.write(json.dumps(event) + "\n")
    return trace


def step_of(branch):
    return premerge.step_of(branch)


def changed_files(main, old, tip):
    """(path, revision that has it): the files the merge adds, changes and
    removes, a removed one in `old`."""
    out = git(main, "diff", "--name-status", "--no-renames", "-z", old, tip)
    fields = [f for f in out.split("\0") if f]
    return [(path, old if status == "D" else tip)
            for status, path in zip(fields[::2], fields[1::2])]


def label_of(main, path, rev, packages):
    """The Bazel label of a file: its package is the nearest directory up
    that has a BUILD file in `rev`."""
    directory = os.path.dirname(path)
    parts = directory.split("/") if directory else []
    for depth in range(len(parts), -1, -1):
        package = "/".join(parts[:depth])
        key = (rev, package)
        if key not in packages:
            packages[key] = any(
                run(main, "git", "cat-file", "-e", "%s:%s" % (
                    rev, os.path.join(package, build))).returncode == 0
                for build in ("BUILD.bazel", "BUILD"))
        if packages[key]:
            return "//%s:%s" % (package, path[len(package):].lstrip("/"))
    return "//:" + path


def is_global(path):
    # A .bzl file is read by the BUILD files that load it, which the graph
    # does not show.
    return (path in GLOBAL_FILES or path.startswith(GLOBAL_DIRS)
            or path.endswith(".bzl"))


def is_docs(path):
    """A file the build does not read: under docs/, but no BUILD file and no
    .bzl file, which are build inputs wherever they are."""
    return (path.startswith(DOCS_DIR) and not is_global(path)
            and os.path.basename(path) not in ("BUILD", "BUILD.bazel"))


def check_red_main(env, main, branch, old, tip, graph, graph_files, trace):
    """Refuses the merge when a red target on main is one it can change.

    `graph` is the TestGraph or None; `graph_files` the (graph, list) paths
    to load it from, read only when a target is red or a trace is on.
    """
    files = changed_files(main, old, tip)
    step = step_of(branch)
    packages = {}
    labels = {path: label_of(main, path, rev, packages) for path, rev in files}
    globals_changed = sorted(p for p, _ in files if is_global(p))
    # The fix is exempt from its own target only.
    red = {t: e for t, e in red_targets(env).items() if e["step"] != step}
    # A trace records the affected set of every merge, red or not.
    if graph is None and graph_files and (red or trace is not None):
        graph = TestGraph.load(*graph_files)
    if trace is not None and graph is None:
        raise NoAnswer("a trace records the merge's affected tests and there "
                       "is no test graph (run it with `bazel run`)")
    affected = (graph.tests_reading(list(labels.values()))
                if graph is not None else [])
    event = {"s": step, "affects": affected, "global": bool(globals_changed),
             "docs": bool(all(is_docs(p) for p, _ in files))}
    if not red:
        return event
    if not globals_changed and graph is None:
        raise NoAnswer("%s are red on main and the merge's affected tests "
                       "are unknown: no test graph (run it with `bazel run`, "
                       "which builds //tools:test_graph)" %
                       ", ".join(sorted(red)))
    blocked = {}
    for target in sorted(red):
        if globals_changed:
            why = "the merge changes the global build input %s, which " \
                  "Bazel's graph does not show" % ", ".join(globals_changed)
        elif target in affected:
            readers = sorted(p for p, label in labels.items()
                             if target in graph.tests_reading([label]))
            why = "it is among the merge's affected tests (it reads %s)" % \
                  ", ".join(readers)
        else:
            continue
        blocked[target] = "%s (owner %s, step %s): %s" % (
            target, red[target]["owner"], red[target]["step"], why)
    if blocked:
        emit(trace, dict(event, ev="refuse"))
        clears = ", ".join("`merge_lane --clear-red %s`" % t for t in blocked)
        raise NoAnswer(
            "main is red, and %s can change it:\n  %s\nIt merges once the "
            "fix lands and the target is cleared (%s), or when the target "
            "is not affected." % (branch, "\n  ".join(blocked.values()),
                                  clears))
    return event


class Gates:
    """Runs the gates of a merge in order. A real merge stops at the first
    Refusal (`reasons` is None); a check collects every one, so that nobody
    learns the reasons one merge attempt at a time."""

    def __init__(self, reasons=None):
        self.reasons = reasons

    def run(self, gate, *args, **kwargs):
        """The gate's value; None when it refused and the refusal was
        collected."""
        try:
            return gate(*args, **kwargs)
        except Refusal as refusal:
            if self.reasons is None:
                raise
            self.reasons.add(refusal)
            return None


@contextlib.contextmanager
def objects_of(lane_dir):
    """Lets git in main read the lane clone's objects without fetching: a
    fetch writes FETCH_HEAD and objects into main, which a check must not.
    GIT_ALTERNATE_OBJECT_DIRECTORIES is a ":"-separated list of object
    directories git searches and never writes to (git(1), "Git Environment
    Variables"); the lane's is appended to any the caller set, and the
    caller's value is restored afterwards."""
    path = git(lane_dir, "rev-parse", "--path-format=absolute", "--git-path",
               "objects")
    saved = os.environ.get(ALTERNATES)
    os.environ[ALTERNATES] = path if not saved else saved + os.pathsep + path
    try:
        yield
    finally:
        if saved is None:
            del os.environ[ALTERNATES]
        else:
            os.environ[ALTERNATES] = saved


def lane_tip(main, lane_dir, branch, fetch, queued=False):
    """The commit of the lane's `refs/heads/BRANCH`, resolved the same way
    for a merge and a check, so that their verdicts agree: a name that is
    no branch (a tag, a full ref) is refused by both. A merge then fetches
    that ref into main and checks that FETCH_HEAD is the commit read; a check
    reads the lane only. `queued`: the branch belongs to a batch member, whose
    missing ref is drift (MemberDrift), not a defect of the tree."""
    ref = "refs/heads/" + branch
    result = run(lane_dir, "git", "rev-parse", "--verify", "--quiet",
                 ref + "^{commit}")
    if result.returncode != 0:
        kind = MemberDrift if queued else Refusal
        raise kind("%s has no branch %s" % (os.path.basename(lane_dir),
                                            branch))
    tip = result.stdout.strip()
    if fetch:
        git(main, "fetch", "--quiet", lane_dir, ref)
        if git(main, "rev-parse", "FETCH_HEAD") != tip:
            raise Refusal("%s moved while it was fetched" % branch)
    return tip


def untracked_in_the_way(main, old, tip):
    """A Refusal naming each untracked path of main that old..tip adds a file
    at, below or above: `git merge --ff-only` refuses to overwrite an
    untracked file, and clean() lets untracked files pass. Ignored files are
    no reason, a merge overwrites those. Reads only."""
    added = set(git(main, "--no-optional-locks", "diff", "--name-only", "-z",
                    "--no-renames", "--diff-filter=A", old,
                    tip).split("\0")) - {""}
    # A nested repository is listed as one entry with a trailing "/"
    # (git-ls-files(1), --others); strip it to compare with added paths.
    untracked = {path.rstrip("/") for path in git(
        main, "--no-optional-locks", "ls-files", "--others",
        "--exclude-standard", "-z").split("\0")} - {""}
    # An untracked "a" blocks an added a/b; an untracked a/b blocks an added
    # "a".
    above = {parent for path in added for parent in parents_of(path)}
    below = {parent for path in untracked for parent in parents_of(path)}
    in_the_way = sorted(untracked & (added | above) | added & below)
    if in_the_way:
        raise NoAnswer(
            "the branch adds files where the main checkout has untracked "
            "ones, which git will not overwrite: %s" % ", ".join(
                in_the_way))


def parents_of(path):
    """The directories above `path`, as git lists paths ("a/b/c": a, a/b)."""
    parts = path.split("/")[:-1]
    return ["/".join(parts[:i + 1]) for i in range(len(parts))]


def guides_problem(env):
    """Why the pinned Google guides cannot be handed to repo_shape.py, or
    None. The main checkout has no bazel-* symlink to find them by: Bazel
    gives merge_lane their directory as data (`--pinned-file`), and a path
    that is not given, or holds no guide, is no answer
    (docs/rules/process/fail-no-answer.md)."""
    pinned = env.pinned_guides
    if not pinned:
        return ("the pinned Google guides were not given (--pinned-file), "
                "which is no answer (%s): repo_shape.py reads them%s" % (
                    FAIL_NO_ANSWER, how_to_run()))
    missing = [name for name in GUIDE_FILES
               if not os.access(os.path.join(pinned, name), os.R_OK)
               or not os.path.isfile(os.path.join(pinned, name))]
    if missing:
        return ("the pinned Google guides at %s are missing %s or cannot be "
                "read, which is no answer (%s): repo_shape.py reads them%s" % (
                    pinned, ", ".join(missing), FAIL_NO_ANSWER,
                    how_to_run()))
    return None


def check_pinned_guides(env):
    reason = guides_problem(env)
    if reason:
        raise NoAnswer(reason)


def check_batch_members(env, repo, batch, old, tip, graph, graph_files, trace):
    """Every member lane's objects stay readable while its range is judged."""
    with contextlib.ExitStack() as stack:
        return check_batch_chain(stack, env, repo, batch, old, tip, graph,
                                 graph_files, trace)


def check_batch_chain(stack, env, repo, batch, old, tip, graph, graph_files,
                      trace):
    """Review and red-main gates for each exact member range, not the tip.

    The caller supplies data, never authority: the chain and patch identity
    are checked here using main's review_verdict, including source reviews.
    """
    if (not isinstance(batch, dict) or batch.get("base") != old
            or not isinstance(batch.get("members"), list)
            or not batch["members"]):
        raise Refusal(
            "invalid batch record or main moved from its tested base")
    parent = old
    events = []
    seen = set()
    for member in batch["members"]:
        fields = ("lane", "branch", "tip", "parent", "integrated")
        if (not isinstance(member, dict)
                or not all(isinstance(member.get(key), str) and member[key]
                           for key in fields)
                or not all(review_verdict.OBJECT_ID.fullmatch(member[key])
                           for key in ("tip", "parent", "integrated"))
                or member["parent"] != parent or member["tip"] in seen):
            raise Refusal("invalid batch member chain")
        seen.add(member["tip"])
        source = os.path.join(env.lanes_root, "lane-" + member["lane"])
        # Each member's records may name commits only its lane holds.
        stack.enter_context(objects_of(source))
        actual = lane_tip(env.main_repo, source, member["branch"], False,
                          queued=True)
        if actual != member["tip"]:
            raise MemberDrift("queued member changed: " + member["branch"])
        if git(source, "status", "--porcelain"):
            raise MemberDrift(
                "queued member is not clean: " + member["branch"])
        integrated = member["integrated"]
        if not is_ancestor(repo, parent, integrated):
            raise Refusal("batch member is not a fast-forward: "
                          + member["branch"])
        why = review_verdict.same_patch_problem(
            repo, parent, member["tip"], integrated)
        if why is not None:
            raise Refusal(why)
        # The ranges are diffed from `parent`; the review-bar tables are
        # main's (`old`), never an unlanded preceding member's.
        check_review(env, repo, member["branch"], parent, member["tip"],
                     old)
        check_review(env, repo, member["branch"], parent, integrated, old)
        events.append(check_red_main(
            env, repo, member["branch"], parent, integrated, graph,
            graph_files, trace))
        parent = integrated
    if parent != tip:
        raise Refusal("batch tip is not the end of its reviewed chain")
    return {"s": step_of(batch["members"][0]["branch"]),
            "affects": sorted({t for e in events for t in e["affects"]}),
            "global": any(e["global"] for e in events),
            "docs": all(e["docs"] for e in events)}


def gates(env, lane, branch, gate, graph, graph_files, trace, fetch,
          batch=None, batch_repo=None):
    """Every gate that runs before main moves, through `gate` (Gates).

    Returns (old, tip, landing): tip is the branch's commit, None only when
    it cannot be resolved (then `old` may be None too, when main cannot be
    read); landing is None when the gates that read old..tip did not run
    because the branch is no fast-forward. `fetch`: take the branch into main
    (a merge) or only read the lane (a check).
    """
    main = env.main_repo
    lane_name = "lane-" + lane
    lane_dir = (batch_repo if batch_repo is not None
                else os.path.join(env.lanes_root, lane_name))
    gate.run(check_pinned_guides, env)
    if not os.path.isdir(lane_dir):
        gate.run(refuse, "no %s at %s" % (lane_name, lane_dir))
        return None, None, None

    def on_main():
        on = git(main, "symbolic-ref", "--short", "HEAD")
        if on != "main":
            raise NoAnswer("the main checkout is not on main (it is on %s)" %
                           on)

    def clean():
        # Untracked files are no reason: git itself refuses to overwrite
        # them. --no-optional-locks: a check leaves even the index's stat
        # cache as it was.
        if git(main, "--no-optional-locks", "status", "--porcelain",
               "--untracked-files=no"):
            raise NoAnswer("the main checkout has uncommitted changes")

    gate.run(on_main)
    gate.run(clean)

    tip = gate.run(lane_tip, main, lane_dir, branch, fetch,
                   batch is not None)
    old = gate.run(git, main, "rev-parse", "HEAD")
    if not tip or not old:
        return old, None, None

    def fast_forward():
        if is_ancestor(main, tip, old):
            raise Refusal("nothing to merge: main already has %s" % branch)
        if not is_ancestor(main, old, tip):
            raise Refusal(
                "%s is not a fast-forward of main: rebase it on main in %s "
                "(a cherry-pick would change the hashes in "
                ".git-blame-ignore-revs)" % (branch, lane_name))
        return True

    # The gates below read old..tip, which says nothing unless it is one.
    if not gate.run(fast_forward):
        return old, tip, None
    gate.run(untracked_in_the_way, main, old, tip)
    if batch is None:
        gate.run(check_review, env, lane_dir, branch, old, tip)
        landing = gate.run(check_red_main, env, main, branch, old, tip, graph,
                           graph_files, trace)
    else:
        landing = gate.run(check_batch_members, env, lane_dir, batch, old,
                           tip, graph, graph_files, trace)
    gate.run(check_premerge, env, main, lane_dir, branch, old, tip,
             traced=fetch)
    gate.run(check, main, "commit_subjects.sh", "bash", SUBJECT_GATE,
             "%s..%s" % (old, tip))
    return old, tip, landing


def refuse(message):
    raise Refusal(message)


def gate_sources():
    """The files of the gate itself, by name in GATE_SOURCE_DIR: merge_lane.py,
    premerge.py and review_verdict.py, the code of its verdicts, each as the
    file this process loaded it from, not a path it was told to read. Under
    `bazel run` that is the runfiles copy, whose content is the source's."""
    return {"merge_lane.py": __file__, "premerge.py": premerge.__file__,
            "review_verdict.py": review_verdict.__file__}


def check_gate_source(env):
    """Refuses to go on when a gate source (gate_sources) is not main's (F218).

    Compares each file's git blob with the one at `refs/heads/main` of the
    main checkout, content and not paths. A source it cannot compare (no
    `main` ref, no such file there, a file it cannot read) is no answer, and
    refuses, never passes (docs/rules/process/fail-no-answer.md).
    """
    main = env.main_repo
    differing = []
    for name, path in gate_sources().items():
        in_main = "%s/%s" % (GATE_SOURCE_DIR, name)
        theirs = run(main, "git", "rev-parse", "--verify", "--quiet",
                     "refs/heads/main:" + in_main)
        mine = run(main, "git", "hash-object", "--no-filters", "--",
                   os.path.abspath(path))
        if theirs.returncode != 0 or mine.returncode != 0:
            raise NoAnswer(
                "cannot tell whether %s is main's (F218, %s), which is no "
                "answer (%s): main has no refs/heads/main:%s, or %s cannot "
                "be read%s" % (name, MERGE_RULE, FAIL_NO_ANSWER, in_main,
                               path, how_to_run()))
        if theirs.stdout.strip() != mine.stdout.strip():
            differing.append("%s (running %s from %s, main's is %s)" % (
                name, mine.stdout.strip()[:12], path,
                theirs.stdout.strip()[:12]))
    if differing:
        raise NoAnswer(
            "%s is not main's: a gating check runs from main's code, never "
            "from the branch's (F218, %s)%s" % (
                "; ".join(differing), MERGE_RULE, how_to_run()))


def how_to_run():
    return (". merge_lane runs from main's tip: land runs it from the gate "
            "checkout `<lane>.gate`, moved to origin/main (the main checkout "
            "is not used for Bazel). If main moved since land fetched, "
            "rebase the branch onto the new origin/main and run land again")


def check_repo_shape(env, directory):
    check(directory, "repo_shape.py", "python3", "-I", REPO_SHAPE,
          "--pinned-guides=" + env.pinned_guides)


def merge_lane(env, lane, branch, graph=None, graph_files=None, trace=None,
               batch=None, batch_repo=None):
    """Fast-forwards main to lane-LANE's BRANCH; returns the report line.

    `graph` is the TestGraph (None: unknown) or `graph_files` the paths to
    load it from when something is red, `trace` a callable that gets
    the events of formal/MergeTrace.tla (None: none).
    """
    main = env.main_repo
    lane_name = "lane-" + lane
    old, tip, landing = gates(env, lane, branch, Gates(), graph,
                              graph_files, trace, fetch=True,
                              batch=batch, batch_repo=batch_repo)
    git(main, "merge", "--quiet", "--ff-only", tip)
    try:
        check_repo_shape(env, main)
    except Refusal:
        # --keep refuses rather than lose a change, and the tree was clean.
        git(main, "reset", "--quiet", "--keep", old)
        raise

    if landing is not None:
        emit(trace, dict(landing, ev="land"))
    with dashboard_lanes.lock(env):
        names = (["lane-" + member["lane"] for member in batch["members"]]
                 if batch is not None else [lane_name])
        for name in names:
            dashboard_lanes.lane_state(env, [name, "clear"])
    count = git(main, "rev-list", "--count", "%s..%s" % (old, tip))
    return "merged %s of %s into main: %s..%s (%s commits)" % (
        branch, lane_name, old[:8], tip[:8], count)


# Not copied: .gitignore ignores /lanes/ (agents' clones, tens of GB) and
# tools/repo_shape.py never names it, as `grep lanes tools/repo_shape.py`
# shows; its walks start at dcfs, bench, tools, test, docs and the like.
NOT_READ_BY_REPO_SHAPE = "lanes"


def with_untracked_of(main, checkout):
    """Copies main's untracked files, ignored ones too, and its empty
    directories (git does not list those) into `checkout` (the branch's
    tree) where the branch has no file: that is the tree a merge leaves in
    main, and repo_shape reads all of it (`git ls-files -co`, directory
    walks and listings). A file the copy cannot read is a Refusal, never a
    pass: the check errs towards refusing. Reads main, writes `checkout`."""
    listed = git(main, "--no-optional-locks", "ls-files", "--others", "-z")
    for path in filter(None, listed.split("\0")):
        path = path.rstrip("/")  # a nested repository is listed as "dir/"
        if path.split("/")[0] == NOT_READ_BY_REPO_SHAPE:
            continue
        copy_untracked(main, checkout, path, os.path.isdir(
            os.path.join(main, path)) and not os.path.islink(
                os.path.join(main, path)))
    for directory, names, files in os.walk(main):
        relative = os.path.relpath(directory, main)
        names[:] = [name for name in names if name != ".git" and not (
            relative == "." and name == NOT_READ_BY_REPO_SHAPE)]
        if not names and not files and relative != ".":
            copy_untracked(main, checkout, relative, True, empty=True)
    return True


def copy_untracked(main, checkout, path, is_tree, empty=False):
    source = os.path.join(main, path)
    target = os.path.join(checkout, path)
    # The branch has a file at the path or above it: that is
    # untracked_in_the_way's reason, and the copy has no place to go.
    if os.path.lexists(target) and not empty or any(
            os.path.exists(parent) and not os.path.isdir(parent)
            for parent in (os.path.join(checkout, up)
                           for up in parents_of(path))):
        return
    try:
        os.makedirs(os.path.dirname(target), exist_ok=True)
        if empty:
            os.makedirs(target, exist_ok=True)
        elif is_tree:
            shutil.copytree(source, target, symlinks=True)
        else:
            shutil.copy2(source, target, follow_symlinks=False)
    except (OSError, shutil.Error) as error:
        raise NoAnswer(
            "main has an untracked file repo_shape would see and the "
            "check cannot copy it, so it cannot tell whether a merge "
            "would pass repo_shape: %s: %s" % (path, error))


def check_lane(env, lane, branch, graph=None, graph_files=None,
               batch=None, batch_repo=None):
    """The reasons a merge of lane-LANE's BRANCH would be refused, all of
    them (an empty list: it would land). It runs the gates of merge_lane
    and changes nothing: no fetch, no merge, no lane state, and no trace
    line (a no-op tracer stands in for the real one, so the trace gate still
    applies).

    repo_shape runs over the tree a merge would leave in main: the branch's
    tree in a shared clone of the lane in a temporary directory, plus main's
    untracked files copied in (with_untracked_of).
    """
    reasons = Reasons()
    lane_dir = (batch_repo if batch_repo is not None
                else os.path.join(env.lanes_root, "lane-" + lane))
    # A merge with DCFS_MERGE_TRACE set refuses when it has no test graph;
    # a tracer that writes nothing makes the check refuse alike.
    trace = (lambda event: None) if env.environ.get(
        "DCFS_MERGE_TRACE") else None
    tip = None
    try:
        # A lane that is missing is gates' first reason; one that is no
        # repository is a reason here, as it is a refusal of a merge.
        with (objects_of(lane_dir) if os.path.isdir(lane_dir)
              else contextlib.nullcontext()):
            _, tip, _ = gates(env, lane, branch, Gates(reasons), graph,
                              graph_files, trace, fetch=False,
                              batch=batch, batch_repo=batch_repo)
    except Refusal as refusal:
        reasons.add(refusal)
    # repo_shape reads the branch's tree, not old..tip, so it runs whenever
    # the branch resolved and it has the guides to read (the reason for a
    # path that is no answer is in `reasons` already).
    if tip is not None and guides_problem(env) is None:
        gate = Gates(reasons)
        with tempfile.TemporaryDirectory() as scratch:
            checkout = os.path.join(scratch, "tree")
            gate.run(git, scratch, "clone", "--quiet", "--shared", "--branch",
                     branch, lane_dir, checkout)
            if os.path.isdir(checkout):
                # A refused copy leaves the tree without files the merge's
                # tree has, so repo_shape's verdict on it could differ from
                # the merge's; the copy's refusal is already the reason.
                if gate.run(with_untracked_of, env.main_repo, checkout):
                    gate.run(check_repo_shape, env, checkout)
    return reasons


def list_red(env):
    record = red_targets(env)
    if not record:
        return "no red targets\n"
    return "".join("%s (owner %s, step %s)\n" % (
        target, entry["owner"], entry["step"])
        for target, entry in sorted(record.items()))


def runfile(path, environ):
    """`path` as given, or, when it is no file, a path in the runfiles tree
    that `bazel run` starts the tool in ($(rlocationpath ...), the way
    tools/reproducible_build.sh finds its data)."""
    if os.path.exists(path):
        return path
    return os.path.join(runfiles_dir(environ, sys.argv[0]), path)


def runfiles_dir(environ, argv0):
    """The runfiles tree. Observed under
    `bazel run //tools/agents:merge_lane -- --list-red`: RUNFILES_DIR is
    unset, sys.argv[0] is the main .py inside the tree
    (`.../merge_lane.runfiles/_main/tools/agents/merge_lane.py`) and the
    working directory is `.../merge_lane.runfiles/_main`. Appending
    ".runfiles" to argv[0] therefore doubles the path. Take the enclosing
    `*.runfiles` directory; when argv[0] is the launcher beside the tree,
    take the tree next to it."""
    if environ.get("RUNFILES_DIR"):
        return environ["RUNFILES_DIR"]
    argv0 = os.path.abspath(argv0)
    # Only the workspace directory marks a tree: a launcher that merely sits
    # under some other `*.runfiles` directory has its own tree beside it.
    directory = argv0
    while directory != os.path.dirname(directory):
        directory, below = os.path.dirname(directory), directory
        if (directory.endswith(".runfiles")
                and os.path.basename(below) == "_main"):
            return directory
    return argv0 + ".runfiles"


def verdict(branch, lane, reasons):
    if not reasons:
        return "ok: %s of lane-%s would merge\n" % (branch, lane)
    return "refused: %s of lane-%s would not merge, for %d %s:\n%s\n" % (
        branch, lane, len(reasons), "reason" if len(reasons) == 1
        else "reasons", "\n".join(
            "- " + reason.replace("\n", "\n  ") for reason in reasons))


def main(argv, env=None, stdout=sys.stdout, stderr=sys.stderr):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--lane", help="the lane's number")
    parser.add_argument("--branch", help="the step branch")
    parser.add_argument("--batch-record",
                        help="the exact integrated member chain")
    parser.add_argument("--batch-repo", help="the standalone batch clone")
    parser.add_argument("--test-graph",
                        help="//tools:test_graph's output (bazel run sets it)")
    parser.add_argument("--test-list",
                        help="//tools:test_list's output (bazel run sets it)")
    parser.add_argument("--pinned-file",
                        help="cppguide.html of the pinned Google guides "
                        "(bazel run sets it); repo_shape.py gets its "
                        "directory")
    parser.add_argument("--check", action="store_true",
                        help="with --lane and --branch: report every reason "
                        "a merge would be refused and change nothing")
    parser.add_argument("--mark-red", metavar="TARGET",
                        help="record TARGET as red on main")
    parser.add_argument("--owner", help="with --mark-red: who fixes it")
    parser.add_argument("--step", help="with --mark-red: the fixing step")
    parser.add_argument("--clear-red", metavar="TARGET",
                        help="remove TARGET from the record")
    parser.add_argument("--list-red", action="store_true",
                        help="print the record")
    args = parser.parse_args(argv)
    env = env or dashboard_lanes.Env.from_environ(os.environ)
    if args.pinned_file:
        env = dataclasses.replace(env, pinned_guides=os.path.dirname(
            os.path.abspath(runfile(args.pinned_file, env.environ))))
    path = env.environ.get("DCFS_MERGE_TRACE")
    trace = file_tracer(path) if path else None
    try:
        if args.mark_red:
            mark_red(env, args.mark_red, args.owner, args.step, trace=trace)
            stdout.write("marked %s red\n" % args.mark_red)
        elif args.clear_red:
            clear_red(env, args.clear_red, trace=trace)
            stdout.write("cleared %s\n" % args.clear_red)
        elif args.list_red:
            stdout.write(list_red(env))
        elif args.lane and args.branch:
            check_gate_source(env)
            batch = None
            if (args.batch_record is None) != (args.batch_repo is None):
                raise NoAnswer(
                    "a batch needs both --batch-record and --batch-repo")
            if args.batch_record is not None:
                try:
                    with open(args.batch_record, encoding="utf-8") as source:
                        batch = json.load(source)
                    if not isinstance(batch, dict):
                        raise NoAnswer("batch record must be an object")
                except (OSError, ValueError) as error:
                    raise NoAnswer("cannot read batch record: %s" % error)
            files = None
            if args.test_graph and args.test_list:
                files = (runfile(args.test_graph, env.environ),
                         runfile(args.test_list, env.environ))
            if args.check:
                reasons = check_lane(env, args.lane, args.branch,
                                     graph_files=files, batch=batch,
                                     batch_repo=args.batch_repo)
                stdout.write(verdict(args.branch, args.lane, reasons))
                return reasons.status()
            stdout.write(merge_lane(env, args.lane, args.branch,
                                    graph_files=files, trace=trace, batch=batch,
                                    batch_repo=args.batch_repo) + "\n")
        else:
            parser.error("give --lane and --branch, or one of --mark-red, "
                         "--clear-red, --list-red")
    except Refusal as refusal:
        stderr.write("merge_lane: %s\n" % refusal)
        return Reasons.of(refusal)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
