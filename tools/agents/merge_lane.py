#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Merge a lane's branch into the main checkout, fast-forward only.

    bazel run //tools/agents:merge_lane -- --lane N --branch BRANCH

It fetches BRANCH from the lane clone, fast-forwards main to it, runs the
commit subject gate over the new commits and `tools/repo_shape.py`, and
clears the lane's state in the dashboard. A branch that main has moved past
is refused, never cherry-picked: a rebase in the lane makes it a
fast-forward, and a fast-forward keeps every commit hash, which the
`.git-blame-ignore-revs` entries need. It never pushes, never squashes and
never runs test_first_tool: those stay with the orchestrator, in the lane.

It enforces the broken-main rule
(docs/rules/process/broken-main-blocks-merges.md). The record of the known-red targets on main is `red_main.json`
in the dashboard directory (DCFS_DASHBOARD_DIR), a target with its owner and
the step that fixes it:

    bazel run //tools/agents:merge_lane -- --mark-red //pkg:test \\
        --owner russ --step F9
    bazel run //tools/agents:merge_lane -- --clear-red //pkg:test
    bazel run //tools/agents:merge_lane -- --list-red

A code merge is refused unless the tree of the branch's tip has a passing
pre-merge record (`bazel test --config=presubmit //...` run in the lane
through tools/agents/bazel_gate.py, which writes it; tools/agents/premerge.py,
tools/agents/README.md, "The pre-merge record"). A merge of docs only needs
none. A code merge that changes C++ also needs the diff-coverage part of that
record, taken on this tree, which says the check found every changed line and
branch covered. merge_lane never runs the tests.

A code merge is also refused once MAX_UNVERIFIED code merges have landed since
main's last full large-tier pass (docs/rules/process/bound-unverified-merges.md;
the message says how the foreman unblocks it); a merge of docs only is never
counted. The foreman records a manual pass from the log of the run:

    python3 -I tools/agents/merge_lane.py --record-large-tier LOG \
        --worktree WORKTREE

which refuses a log that is no evidence of a pass (tools/agents/large_tier.py,
tools/agents/README.md, "The large-tier pass"). DCFS_MERGEBOUND_TRACE names a
file to which it appends the events formal/MergeBoundTrace.tla validates.

A merge is refused, naming the target, why and what clears it, when a red
target is among the tests the changed files reach (the data-dependency graph
of //tools:test_graph, Bazel's rdeps) or when the merge changes a global
build input (GLOBAL_INPUTS); the step that is the target's fix, and a merge
of docs only, are exempt. DCFS_MERGE_TRACE names a file to which it appends
the events formal/MergeTrace.tla validates.

    bazel run //tools/agents:merge_lane -- --check --lane N --branch BRANCH

runs every gate a merge runs, through the same code, and changes nothing: it
prints the verdict and every reason the merge would be refused, and exits 1
if there is one. Untracked files in the main checkout count as a merge sees
them: one that the branch adds a file at is a reason, and repo_shape runs over
a copy of the branch's tree with main's untracked files copied in. A file the
copy cannot read is a reason too: the check errs towards refusing.

The main checkout is the orchestrator's (DCFS_MAIN_REPO, default
~/Sources/dircachefs); a dirty one is refused. Exit status 1 names the
refusal on stderr and leaves main where it was.
"""

import argparse
import contextlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ElementTree

# python3 -I leaves the script's directory off sys.path:
# https://docs.python.org/3/using/cmdline.html#cmdoption-I
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dashboard_lanes  # noqa: E402
import large_tier  # noqa: E402
import premerge  # noqa: E402

SUBJECT_GATE = os.path.join(".github", "ci", "commit_subjects.sh")
REPO_SHAPE = os.path.join("tools", "repo_shape.py")


# The bound on code merges since main's last full large-tier pass
# (docs/rules/process/bound-unverified-merges.md, formal/README-mergebound.md,
# "The value of N"; the one place it is set).
MAX_UNVERIFIED = 16
# The record of merges, one JSON line per merge in the dashboard directory:
# {"tip": commit, "kind": "code" or "doc"}. A pass is a main commit where the
# large tier passed: a successful push run of workflow CI in ci.json whose
# `full` jobs succeeded (only the last 12 runs, tools/agents/dashboard_lanes.py,
# so merge_lane keeps each one it sees in SEEN_PASSES, append-only) or a
# line of MANUAL_PASSES, which `--record-large-tier` writes from the log of a
# manual run: a JSON line with the evidence (large_tier.py), checked again when
# it is read. The older file of the same name, large_tier_manual.txt, a commit
# per line with no counts, is not read: none of its passes was valid.
# All are in the dashboard directory.
MERGES = "large_tier_merges.jsonl"
MANUAL_PASSES = "large_tier_manual.jsonl"
SEEN_PASSES = "large_tier_passes.txt"
CI_WORKFLOW = "CI"
# The local large tier (the sizes of CI's `full` job). test.sh applies --sizes
# only with --shard (its "Sharding" header), and `--config=fast` adds
# --test_size_filters=small (`test:fast` in .bazelrc), so neither --config=fast
# nor a missing --shard may be in it: with them it ran 578 small tests and no
# large one (docs/plan/notes/test-regime-2026-10-29.md, "Why"). One guest at a
# time and uncached, so that the pass is a run and not a cache hit. With
# DCFS_CI_KVM=1: without it test.sh leaves out six pjdfstest xfs and btrfs
# tests (a local pass of 52 of the 58 targets).
LARGE_TIER_COMMAND = ("DCFS_CI_KVM=1 .github/ci/test.sh --sizes=large,enormous "
                      "--shard=0/1 --local_test_jobs=1 "
                      "--cache_test_results=no")
# What records the run (record_large_tier), from the checkout of the repository
# the foreman is in: no Bazel, and no test graph, which it does not read.
LARGE_TIER_RECORD = ("python3 -I tools/agents/merge_lane.py "
                     "--record-large-tier LOG --worktree WORKTREE")
# Where the trace TLC checks against formal/MergeBoundTrace.tla is written
# (DCFS_MERGE_TRACE is formal/MergeTrace.tla's).
BOUND_TRACE_ENV = "DCFS_MERGEBOUND_TRACE"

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

# A change below these is docs only and always lands (the rule: plan and
# docs-only changes).
DOCS_DIR = "docs/"


class Refusal(Exception):
    """The merge did not happen, or was undone; the message says why."""


def run(repo, *command):
    return subprocess.run(
        command, cwd=repo, capture_output=True, text=True, check=False)


def git(repo, *args):
    """git's stdout, stripped; a Refusal that quotes git's stderr on failure."""
    result = run(repo, "git", *args)
    if result.returncode != 0:
        raise Refusal("git %s failed: %s" % (" ".join(args),
                                             result.stderr.strip()))
    return result.stdout.strip()


def is_ancestor(repo, ancestor, descendant):
    """Whether `ancestor` is reachable from `descendant`.

    merge-base --is-ancestor answers 1 for "no"; any other status is an error.
    """
    result = run(repo, "git", "merge-base", "--is-ancestor", ancestor,
                 descendant)
    if result.returncode not in (0, 1):
        raise Refusal("git merge-base failed: %s" % result.stderr.strip())
    return result.returncode == 0


def check(repo, name, *command):
    """Runs a gate in repo; a Refusal with its output if it fails."""
    result = run(repo, *command)
    if result.returncode != 0:
        raise Refusal("%s failed:\n%s" % (
            name, (result.stdout + result.stderr).strip()))


def bound_trace(env, event):
    """Appends one event to $DCFS_MERGEBOUND_TRACE, when it is set."""
    path = env.environ.get(BOUND_TRACE_ENV)
    if path:
        with open(path, "a", encoding="utf-8") as f:
            f.write(json.dumps({"ev": event.pop("ev"), "n": MAX_UNVERIFIED,
                                **event}) + "\n")


def is_doc_file(path):
    return path.startswith("docs/") or path.endswith(".md")


def merge_kind(repo, old, tip):
    """"doc" if the commits old..tip change only documents, else "code"."""
    paths = git(repo, "diff", "--name-only", "--no-renames", "-z", old, tip)
    if any(not is_doc_file(p) for p in paths.split("\0") if p):
        return "code"
    return "doc"


def read_lines(path):
    try:
        with open(path, encoding="utf-8") as f:
            return f.read().splitlines()
    except FileNotFoundError:
        return []


def recorded_merges(env):
    merges = []
    for line in read_lines(env.path(MERGES)):
        try:
            record = json.loads(line)
        except ValueError:
            continue
        # A line that is JSON but no object (5, null) is as malformed.
        if isinstance(record, dict):
            merges.append(record)
    return merges


def resolve_pass(repo, sha, head):
    """The full commit `sha` names if it is at or before head, else ""."""
    if not re.fullmatch("[0-9a-f]{4,40}", sha):
        return ""
    result = run(repo, "git", "rev-parse", "--verify", "--quiet",
                 sha + "^{commit}")
    full = result.stdout.strip() if result.returncode == 0 else ""
    return full if full and is_ancestor(repo, full, head) else ""


def large_tier_passed(env, repo, run_id):
    """Whether every `full` job of CI run `run_id` succeeded.

    ci.json has only the run's conclusion, which is "success" for a run whose
    `full` job was skipped (the large tier: .github/workflows/ci.yml, a matrix
    named "full (SHARD)"); `gh run view --json jobs` has the jobs. A failing
    or missing gh, or a run with no such job, is no pass.
    """
    # Env.runner is the seam the dashboard's gh calls use
    # (dashboard.py: `env.runner or subprocess.run`); `run` has none.
    runner = env.runner or subprocess.run
    try:
        result = runner(["gh", "run", "view", run_id, "--json", "jobs"],
                        cwd=repo, capture_output=True, text=True, check=False)
    except OSError:  # no gh on PATH: the run cannot be shown
        return False
    if result.returncode != 0:
        return False
    try:
        data = json.loads(result.stdout)
    except ValueError:
        return False
    jobs = data.get("jobs") if isinstance(data, dict) else None
    if not isinstance(jobs, list):
        return False
    full = [j for j in jobs if isinstance(j, dict) and (
        j.get("name") == "full" or str(j.get("name")).startswith("full ("))]
    return bool(full) and all(j.get("conclusion") == "success" for j in full)


def manual_passes(env, repo, head):
    """(the commits of main at or before head that MANUAL_PASSES has an
    accepted pass at, the lines of the passes it does not accept, as text).

    A line is accepted when large_tier.problem finds the evidence of a pass in
    it and its commit is main's, at or before head; one that is evidence of
    nothing is no answer, never a pass (docs/rules/process/fail-no-answer.md),
    and is named in the refusal. A line for a commit that main does not have
    is ignored, as the commits of the other records are.
    """
    passes, rejected = [], []
    for number, line in enumerate(read_lines(env.path(MANUAL_PASSES)), 1):
        if not line.strip():
            continue
        try:
            record = json.loads(line)
            why = large_tier.problem(record)
        except ValueError:
            record, why = None, large_tier.Problem(
                "unparseable", "the line is not JSON")
        if why is not None:
            commit = record.get("commit") if isinstance(record, dict) else None
            rejected.append("%s: %s" % (
                commit[:8] if isinstance(commit, str) else "line %d" % number,
                why))
            continue
        full = resolve_pass(repo, record["commit"], head)
        if full:
            passes.append(full)
    return passes, rejected


def recorded_passes(env, repo, head, keep):
    """The commits of main (at or before head) the large tier passed at.

    With `keep`, a pass ci.json shows is appended to SEEN_PASSES, so that it
    stays when ci.json's window has moved on and gh is asked once per run; a
    check passes False and writes nothing.
    """
    try:
        with open(env.path("ci.json"), encoding="utf-8") as f:
            runs = json.load(f)
    except (FileNotFoundError, ValueError):
        runs = []
    passes = []
    for line in read_lines(env.path(SEEN_PASSES)):
        full = resolve_pass(repo, line.strip(), head)
        if full:
            passes.append(full)
    passes.extend(manual_passes(env, repo, head)[0])
    for run_ in runs:
        if not (isinstance(run_, dict) and run_.get("workflow") == CI_WORKFLOW
                and run_.get("result") == "success"
                and run_.get("trigger") == "push"):
            continue
        full = resolve_pass(repo, str(run_.get("commit", "")), head)
        if (not full or full in passes
                or not large_tier_passed(env, repo, str(run_.get("run")))):
            continue
        passes.append(full)
        if keep:
            os.makedirs(env.dashboard_dir, exist_ok=True)
            with open(env.path(SEEN_PASSES), "a", encoding="utf-8") as f:
                f.write(full + "\n")
    return passes


def unverified(env, repo, head, keep):
    """(code merges since the last pass, merges the last pass covers, it).

    A pass at a main commit covers the merges whose tips it contains: a
    prefix of the record, as main is linear. So the newest pass covers the
    most (one is_ancestor per pass finds it, passes being on one line) and
    the covered merges are found by bisection over the record, in order of
    landing: git runs are linear in the passes and logarithmic in the merges.
    """
    merges = recorded_merges(env)
    passes = recorded_passes(env, repo, head, keep)
    if not passes:
        return sum(1 for m in merges if m.get("kind") == "code"), 0, ""
    newest = passes[0]
    for later in passes[1:]:
        if is_ancestor(repo, newest, later):
            newest = later
    low, high = 0, len(merges)  # merges[:low] are covered
    while low < high:
        middle = (low + high + 1) // 2
        if is_ancestor(repo, str(merges[middle - 1].get("tip", "")), newest):
            low = middle
        else:
            high = middle - 1
    covered, last = low, (newest if low else "")
    count = sum(1 for m in merges[covered:] if m.get("kind") == "code")
    return count, covered, last


def refusal_text(env, count, last, rejected=()):
    text = (
        "%d code merges since main's last full large-tier pass (limit %d, "
        "MAX_UNVERIFIED in tools/agents/merge_lane.py); last pass: %s.\n"
        "To unblock: the merging foreman runs the large tier locally at "
        "main's tip, in a worktree of main (a lane checked out at main, not "
        "the main checkout), one guest at a time and uncached "
        "(`%s`, without `--config=fast`, which keeps only small tests, and "
        "with access to /dev/kvm), with its output, stdout and stderr, in a "
        "file LOG. Only if it passes, record the run, which clears the "
        "count: `%s` (it appends the evidence to %s, and refuses a log that "
        "lists no test, has not a result for each listed test, has no result "
        "of a large or enormous test or has not the summary of a run that "
        "passed: docs/rules/process/fail-no-answer.md). If it is red, record "
        "nothing: mark each red target with an owner and a step "
        "(`merge_lane --mark-red TARGET --owner OWNER --step STEP`); the "
        "bisection is at most 4 large runs "
        "(docs/rules/process/bound-unverified-merges.md). A successful `full` "
        "job of a push run of CI (in %s) at a main commit clears it too. "
        "Doc-only merges are not counted." % (
            count, MAX_UNVERIFIED, last[:8] or "none", LARGE_TIER_COMMAND,
            LARGE_TIER_RECORD, env.path(MANUAL_PASSES), env.path("ci.json")))
    if rejected:
        text += ("\nRecorded large-tier passes not accepted (%s):\n%s" % (
            env.path(MANUAL_PASSES), "\n".join("- " + r for r in rejected)))
    return text


def check_premerge(env, main, lane_dir, branch, old, tip, traced=False):
    """Refuses a code merge whose tip's tree has no usable pre-merge record
    (premerge.problem names the shapes of no answer). A merge of docs only,
    which the broken-main rule also leaves alone (is_docs), needs none.
    Nothing is run here: the record is what bazel_gate.py wrote when the
    lane's run passed.

    `traced`: a merge, not a check, so the decision is a trace event
    (premerge.TRACE_ENV): check_accept stands for EvValid(m) holding where
    the merge lands, check_refuse (with the shape as its reason) for
    EvValid(m) failing, after which the lane runs again (Redo(m)), in the
    combined merge-gate model (formal/mergegate_combined.tla on
    commit 3308282b).
    """
    if all(is_docs(path) for path, _ in changed_files(main, old, tip)):
        return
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
        why = premerge.coverage_problem(
            record, tree, changed, lambda base: base_holds(main, base, old))
    event = {"s": step_of(branch), "tree": tree}
    if why is None:
        if traced:
            premerge.trace(env.environ, dict(event, ev="check_accept"))
        return
    if traced:
        premerge.trace(env.environ,
                       dict(event, ev="check_refuse", reason=why.reason))
    raise Refusal(
        "%s has no passing pre-merge record for its tree %s (%s): %s.\n"
        "Commit the work, so that the tree is clean, and run in the lane:\n"
        "  cd %s && %s >| .review/presubmit.log 2>&1\n"
        "bazel_gate.py writes the record when Bazel exits 0 on that tree, "
        "HEAD unmoved. Any other target pattern or test filter is not the "
        "pre-merge run and writes none. Docs-only merges need none "
        "(tools/agents/README.md, \"The pre-merge record\")." % (
            branch, tree[:12], premerge.record_path(env.dashboard_dir, tree),
            why, lane_dir, premerge.COMMAND))


def base_holds(main, base, old):
    """Whether `base` is `old` or before it: the range from it to the tip
    holds everything old..tip changes. A part's base that is no full commit
    id, or no commit of main's, does not (a name would be read as an option or
    a ref)."""
    if not re.fullmatch(r"[0-9a-f]{40}", base):
        return False
    return run(main, "git", "merge-base", "--is-ancestor", base,
               old).returncode == 0


def check_unverified(env, main, old, tip, keep):
    """Refuses a code merge at the bound; returns (kind, count), the merge's
    kind and the code merges unverified before it. `keep`: a merge, which
    keeps the passes it sees and writes the trace; a check writes nothing."""
    kind = merge_kind(main, old, tip)
    count, covered, last = unverified(env, main, old, keep)
    if keep and covered:
        bound_trace(env, {"ev": "pass", "at": covered})
    if kind == "code" and count >= MAX_UNVERIFIED:
        if keep:
            bound_trace(env, {"ev": "refuse", "unverified": count})
        raise Refusal(refusal_text(
            env, count, last, manual_passes(env, main, old)[1]))
    return kind, count


def record_large_tier(env, log, worktree, now=premerge.utc_now):
    """Records the large-tier pass the log of a run shows, at the commit of
    the worktree it ran in; returns the line to print. A Refusal, with nothing
    recorded, when the log is no evidence of a pass (large_tier.problem) or
    the worktree is not a clean checkout (the run was of its commit, and not of
    a commit and changes) or its commit is not one of main's (the gate would
    ignore the pass and keep refusing, with no word why)."""
    try:
        with open(log, encoding="utf-8", errors="replace") as f:
            text = f.read()
    except OSError as error:
        raise Refusal("cannot read the log %s: %s" % (log, error))
    try:
        _, head, _, clean = premerge.tree_state(worktree)
    except premerge.GitFailure as error:
        raise Refusal("%s is no git checkout (%s)" % (worktree, error))
    if not clean:
        raise Refusal("the worktree %s is not clean (git status --porcelain): "
                      "the run was of its commit, and a pass is recorded "
                      "at a commit" % worktree)
    main_tip = run(env.main_repo, "git", "rev-parse", "--verify", "--quiet",
                   "main^{commit}").stdout.strip()
    if not main_tip or not resolve_pass(env.main_repo, head, main_tip):
        raise Refusal("the worktree %s is at %s, which is not a commit of main "
                      "(at or before its tip): the gate counts a pass only at "
                      "one. Check out main's: git worktree add --detach "
                      "WORKTREE main" % (worktree, head[:12]))
    record = large_tier.make_record(large_tier.read_log(text), head, now())
    why = large_tier.problem(record)
    if why is not None:
        raise Refusal("the log %s is no evidence of a large-tier pass: %s" % (
            log, why))
    os.makedirs(env.dashboard_dir, exist_ok=True)
    with open(env.path(MANUAL_PASSES), "a", encoding="utf-8") as f:
        f.write(json.dumps(record, sort_keys=True) + "\n")
    return "recorded a large-tier pass at %s: %s" % (
        head[:12], large_tier.summary(record))


def record_merge(env, tip, kind, count):
    """Records a landed merge: the record the count reads, and the trace."""
    os.makedirs(env.dashboard_dir, exist_ok=True)
    with open(env.path(MERGES), "a", encoding="utf-8") as f:
        f.write(json.dumps({"tip": tip, "kind": kind}) + "\n")
    bound_trace(env, {"ev": "merge_" + kind, "unverified": count})


class TestGraph:
    """Which tests read which labels, from the genquery outputs
    //tools:test_graph (`bazel query --output=xml --noimplicit_deps` of the
    rules the tests reach) and //tools:test_list (the labels of the tests).

    Bazel builds them before `bazel run` starts the tool, because the tool
    cannot run `bazel query` under the output-base lock `bazel run` holds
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
            raise Refusal("the test graph is not Bazel's XML: %s" % error)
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
            raise Refusal("cannot read the test graph: %s" % error)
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
        raise Refusal("%s is not JSON: %s" % (path, error))
    if not isinstance(record, dict):
        raise Refusal("%s is not a map of targets" % path)
    for target, entry in record.items():
        for key in ("owner", "step"):
            if (not isinstance(entry, dict)
                    or not str(entry.get(key, "")).strip()):
                raise Refusal("%s: %s has no %s" % (path, target, key))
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
    if all(is_docs(path) for path, _ in files):
        return {"s": step, "affects": [], "global": False, "docs": True}
    packages = {}
    labels = {path: label_of(main, path, rev, packages) for path, rev in files}
    globals_changed = sorted(p for p, _ in files if is_global(p))
    # The fix is exempt from its own target only.
    red = {t: e for t, e in red_targets(env).items() if e["step"] != step}
    # A trace records the affected set of every merge, red or not.
    if graph is None and graph_files and (red or trace is not None):
        graph = TestGraph.load(*graph_files)
    if trace is not None and graph is None:
        raise Refusal("a trace records the merge's affected tests and there "
                      "is no test graph (run it with `bazel run`)")
    affected = (graph.tests_reading(list(labels.values()))
                if graph is not None else [])
    event = {"s": step, "affects": affected, "global": bool(globals_changed),
             "docs": False}
    if not red:
        return event
    if not globals_changed and graph is None:
        raise Refusal("%s are red on main and the merge's affected tests "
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
        raise Refusal(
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
            self.reasons.append(str(refusal))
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


def lane_tip(main, lane_dir, branch, fetch):
    """The commit of the lane's `refs/heads/BRANCH`, resolved the same way
    for a merge and a check, so that their verdicts agree: a name that is
    no branch (a tag, a full ref) is refused by both. A merge then fetches
    that ref into main and checks that FETCH_HEAD is the commit read; a check
    reads the lane only."""
    ref = "refs/heads/" + branch
    result = run(lane_dir, "git", "rev-parse", "--verify", "--quiet",
                 ref + "^{commit}")
    if result.returncode != 0:
        raise Refusal("%s has no branch %s" % (os.path.basename(lane_dir),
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
        raise Refusal(
            "the branch adds files where the main checkout has untracked "
            "ones, which git will not overwrite: %s" % ", ".join(
                in_the_way))


def parents_of(path):
    """The directories above `path`, as git lists paths ("a/b/c": a, a/b)."""
    parts = path.split("/")[:-1]
    return ["/".join(parts[:i + 1]) for i in range(len(parts))]


def gates(env, lane, branch, gate, graph, graph_files, trace, fetch):
    """Every gate that runs before main moves, through `gate` (Gates).

    Returns (old, tip, landing, bound): tip is the branch's commit, None
    only when it cannot be resolved (then `old` may be None too, when main
    cannot be read); landing is None when the gates that read old..tip did
    not run because the branch is no fast-forward; bound is (kind, count) of
    the merge, None when the bound's gate refused or did not run. `fetch`:
    take the branch into main (a merge) or only read the lane (a check).
    """
    main = env.main_repo
    lane_name = "lane-" + lane
    lane_dir = os.path.join(env.lanes_root, lane_name)
    if not os.path.isdir(lane_dir):
        gate.run(refuse, "no %s at %s" % (lane_name, lane_dir))
        return None, None, None, None

    def on_main():
        on = git(main, "symbolic-ref", "--short", "HEAD")
        if on != "main":
            raise Refusal("the main checkout is not on main (it is on %s)" %
                          on)

    def clean():
        # Untracked files are no reason: git itself refuses to overwrite
        # them. --no-optional-locks: a check leaves even the index's stat
        # cache as it was.
        if git(main, "--no-optional-locks", "status", "--porcelain",
               "--untracked-files=no"):
            raise Refusal("the main checkout has uncommitted changes")

    gate.run(on_main)
    gate.run(clean)

    tip = gate.run(lane_tip, main, lane_dir, branch, fetch)
    old = gate.run(git, main, "rev-parse", "HEAD")
    if not tip or not old:
        return old, None, None, None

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
        return old, tip, None, None
    gate.run(untracked_in_the_way, main, old, tip)
    landing = gate.run(check_red_main, env, main, branch, old, tip, graph,
                       graph_files, trace)
    gate.run(check_premerge, env, main, lane_dir, branch, old, tip,
             traced=fetch)
    bound = gate.run(check_unverified, env, main, old, tip, fetch)
    gate.run(check, main, "commit_subjects.sh", "bash", SUBJECT_GATE,
             "%s..%s" % (old, tip))
    return old, tip, landing, bound


def refuse(message):
    raise Refusal(message)


def check_repo_shape(directory):
    check(directory, "repo_shape.py", "python3", "-I", REPO_SHAPE)


def merge_lane(env, lane, branch, graph=None, graph_files=None, trace=None):
    """Fast-forwards main to lane-LANE's BRANCH; returns the report line.

    `graph` is the TestGraph (None: unknown) or `graph_files` the paths to
    load it from when something is red, `trace` a callable that gets
    the events of formal/MergeTrace.tla (None: none).
    """
    main = env.main_repo
    lane_name = "lane-" + lane
    old, tip, landing, bound = gates(env, lane, branch, Gates(), graph,
                                     graph_files, trace, fetch=True)
    git(main, "merge", "--quiet", "--ff-only", tip)
    try:
        check_repo_shape(main)
    except Refusal:
        # --keep refuses rather than lose a change, and the tree was clean.
        git(main, "reset", "--quiet", "--keep", old)
        raise

    if landing is not None:
        emit(trace, dict(landing, ev="land"))
    record_merge(env, tip, *bound)
    with dashboard_lanes.lock(env):
        dashboard_lanes.lane_state(env, [lane_name, "clear"])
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
        raise Refusal(
            "main has an untracked file repo_shape would see and the "
            "check cannot copy it, so it cannot tell whether a merge "
            "would pass repo_shape: %s: %s" % (path, error))


def check_lane(env, lane, branch, graph=None, graph_files=None):
    """The reasons a merge of lane-LANE's BRANCH would be refused, all of
    them (an empty list: it would land). It runs the gates of merge_lane
    and changes nothing: no fetch, no merge, no lane state, and no trace
    line (a no-op tracer stands in for the real one, so the trace gate still
    applies).

    repo_shape runs over the tree a merge would leave in main: the branch's
    tree in a shared clone of the lane in a temporary directory, plus main's
    untracked files copied in (with_untracked_of).
    """
    reasons = []
    lane_dir = os.path.join(env.lanes_root, "lane-" + lane)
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
            _, tip, _, _ = gates(env, lane, branch, Gates(reasons), graph,
                                 graph_files, trace, fetch=False)
    except Refusal as refusal:
        reasons.append(str(refusal))
    # repo_shape reads the branch's tree, not old..tip, so it runs whenever
    # the branch resolved.
    if tip is not None:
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
                    gate.run(check_repo_shape, checkout)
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
    parser.add_argument("--test-graph",
                        help="//tools:test_graph's output (bazel run sets it)")
    parser.add_argument("--test-list",
                        help="//tools:test_list's output (bazel run sets it)")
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
    parser.add_argument("--record-large-tier", metavar="LOG",
                        help="record the large-tier pass that the log of "
                        "the run shows, at the commit of --worktree")
    parser.add_argument("--worktree", help="with --record-large-tier: the "
                        "clean checkout the run was in")
    args = parser.parse_args(argv)
    env = env or dashboard_lanes.Env.from_environ(os.environ)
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
        elif args.record_large_tier:
            if not args.worktree:
                parser.error("--record-large-tier needs --worktree")
            stdout.write(record_large_tier(
                env, args.record_large_tier, args.worktree) + "\n")
        elif args.lane and args.branch:
            files = None
            if args.test_graph and args.test_list:
                files = (runfile(args.test_graph, env.environ),
                         runfile(args.test_list, env.environ))
            if args.check:
                reasons = check_lane(env, args.lane, args.branch,
                                     graph_files=files)
                stdout.write(verdict(args.branch, args.lane, reasons))
                return 1 if reasons else 0
            stdout.write(merge_lane(env, args.lane, args.branch,
                                    graph_files=files, trace=trace) + "\n")
        else:
            parser.error("give --lane and --branch, or one of --mark-red, "
                         "--clear-red, --list-red, --record-large-tier")
    except Refusal as refusal:
        stderr.write("merge_lane: %s\n" % refusal)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
