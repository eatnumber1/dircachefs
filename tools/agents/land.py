#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Land a lane's step branch: review, presubmit, check, merge.

    python3 -I lanes/lane-N.gate/tools/agents/land.py --lane N --branch BRANCH

With --dry-run added, it runs step 1 only (F867) and changes nothing: no
regate, no tip rewrite, no hand over, no presubmit, no lock, no merge.

Main's copy, in the gate checkout beside the lane (foreman.py makes it; it
is a worktree at origin/main), never the branch's own tools/agents/land.py:
a branch that edits land.py is landed by main's (F474). A copy started from
the lane hands over to the gate's. Run with the branch checked out in the
lane. The check and the merge run one land at a time: land takes the land lock
(an flock(2) on `lanes/.land.lock`, let go when the process ends) before
step 4 and holds it to the merge, saying "waiting for the land lock" while
another land has it, so that a land that has passed its checks cannot lose
to another land whose merge moves main (Main, msgs 588 and 589, 2026-11-07); the
presubmit, the long part, runs outside it. The steps
run in `lanes/lane-N`, the checkout `--lane` names, one attempt each (steps
2 to 5 run a second time only after a regate), no retries,
stopping at the first failure with

    land: step K (NAME) failed: WHY

and the last 20 lines of that step's log (`.review/land-NAME.log`, both
streams, truncated, as `>| .review/land-NAME.log 2>&1` writes it), exit 1:

1. ancestor: `git fetch -q origin`, then the tree must be clean (`git status
   --porcelain` empty; else it names "rebase onto origin/main in the lane and
   run land again") and origin/main an ancestor of HEAD. A main that moved
   (another land merged) is the regate, here and before anything is gated:
   land hands over to main's land.py if that is not this one, rebases the
   branch, carries the verdicts and runs step 1 again; a conflict or a
   record that cannot be carried is the refusal, the branch put back where
   it was.
   A followups row that is new in the branch needs a number
   `dashboard_lanes.py f-number allocate` issued, and no number may be on two
   rows (F524): the register is that host's file, which repo_shape cannot
   read. Every row origin/main has must still be there, and once main holds
   one file per row (docs/plan/followups/, F853) the single
   docs/plan/followups.tsv may not come back.
2. review: the branch adds a commit to origin/main, and the review verdicts
   recorded for the tree of HEAD pass (review_verdict.judge, which merge_lane
   runs again in steps 4 and 5; a step merges after its review,
   docs/rules/process/step-review.md); a Reviewed-By
   trailer of an earlier commit of the branch is one a record of that
   commit's tree gives. Then the tip is rewritten with the trailers of the
   records, its tree, parents, author and committer kept, unless it already
   carries exactly those (tools/agents/README.md, "review_verdict").
3. presubmit: GATE is first moved to origin/main, as in step 4; then
   `python3 -I GATE/tools/agents/bazel_gate.py bazel test --config=presubmit
   //... --ui_event_filters=+info,+stdout,+stderr,+fail
   --test_output=errors` runs in the lane (its warm Bazel output base),
   where GATE is `lanes/lane-N.gate`, main's tip: the harness that writes the
   pre-merge record for the lane's tree is main's (F417; tools/agents/README.md,
   "The pre-merge record").
4. check: the land lock is taken here, then a fetch and the ancestor test of
   step 1 again: a main that moved since the branch was gated (another land
   merged) is the regate (F549, once under the lock; below), the review and
   presubmit running again under the lock, where Bazel's cache holds what
   the rebase left as it was. Then GATE is moved to origin/main (git only,
   detached, forced).
   Bazel builds //tools/agents:merge_lane in the lane, through GATE's
   bazel_gate.py (the lane's warm base; Bazel never runs in GATE), and the
   test graph, test list and pinned Google guide are read from that binary's
   runfiles tree, then `python3 -I GATE/tools/agents/merge_lane.py
   --check --lane N --branch BRANCH --test-graph ... --test-list ...
   --pinned-file ...` runs in GATE, every reason a merge would be refused.
   The lane is never switched to another commit.
5. merge: first a fetch and the ancestor test of step 1 again. Under the
   lock only a push that did not take it can have moved main; that, as the
   move step 4 finds, is the regate (F549, once under the lock): land
   rebases the branch onto origin/main in the lane, carries the
   verdicts of the old tip to the new one (review_verdict.rebased_entries:
   only a rebase that keeps the patch), and runs steps 2 to 5 again, the
   gate checkout moving to the new main with step 3. A conflict, a record
   that cannot be carried or a second move ("main moved again after the
   regate") is refused; the first two put
   the branch back where it was, any later failure leaves it rebased, its
   records carried. Then the inputs and the merge command, the same
   without --check, run as in step 4 after GATE is moved to origin/main
   again, and land prints merge_lane's `merged BRANCH ... a..b` line and
   exits 0.

What is main's and what is the branch's: land.py itself and step 2's
review_verdict are main's because the entry point is GATE's land.py, which
starts again once if the move to origin/main changed its bytes (F474); the
presubmit's own steps (//tools/diff_coverage:check, .github/ci/filter_lcov.sh,
the test graph and the branch's `.bazelrc` --config=presubmit) are the
branch's. The harness of steps 3 to 5 (bazel_gate.py, premerge.py) and
merge_lane.py (with the review_verdict.py it loads) are main's, from GATE.

Each step prints its name when it starts and its duration when it ends
(time.monotonic, for the human; no timeout anywhere). The runner is dumb on
purpose: no model calls, no polling, no loops, and it never pushes
or resets, but for the regate (one at step 1, one under the lock) -- the
merge itself is merge_lane's, which never pushes either. Its writes to the
branch are the tip's message in step 2 and that rebase (undone when its
verdicts cannot be carried).
"""

import argparse
import contextlib
import fcntl
import json
import os
import subprocess
import sys
import time

# python3 -I leaves the script's directory off sys.path:
# https://docs.python.org/3/using/cmdline.html#cmdoption-I
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dashboard_lanes  # noqa: E402
import followups  # noqa: E402
import merge_queue  # noqa: E402
import review_findings  # noqa: E402
import review_verdict  # noqa: E402

# The sources of main's land this process runs on (F474): land.py and every
# module of the gate checkout's tools/agents that it loads (review_verdict
# loads premerge and slice_score, which loads review_findings;
# dashboard_lanes loads priority_class, which loads tell, and main_inbox,
# which loads inbox and liveness_scan); SelfFilesTest in land_test.py walks
# the imports and holds the list to them.
SELF_FILES = ("land.py", "review_verdict.py", "dashboard_lanes.py",
              "premerge.py", "followups.py", "priority_class.py", "tell.py",
              "slice_score.py", "review_findings.py", "main_inbox.py",
              "inbox.py", "liveness_scan.py", "admission_policy.py",
              "admission_reservations.py", "api_credit.py", "merge_queue.py")


def read_sources(directory):
    """The bytes of SELF_FILES in `directory` (None for one that is not
    there): what a process started on, to compare with what the gate
    checkout holds after it moves."""
    sources = {}
    for name in SELF_FILES:
        try:
            with open(os.path.join(directory, name), "rb") as f:
                sources[name] = f.read()
        except OSError:
            sources[name] = None
    return sources


STARTED_WITH = read_sources(os.path.dirname(os.path.abspath(__file__)))

# The steps' logs, in the lane: both streams of a step's commands, truncated
# at the step's first command and appended after, which is what the shell's
# `>|` (write, clobbering) and `2>&1` do for the one-command steps.
LOG_DIR = ".review"
STEP_LOG = os.path.join(LOG_DIR, "land-%s.log")
# The tail a failed step prints: the land spec's "the last 20 lines of that
# step's log".
TAIL_LINES = 20
# The advice a refusal names when the branch is not on main: the regate
# rebases it by itself, so this is for a regate that failed.
REBASE_ADVICE = "rebase onto origin/main in the lane and run land again"
# What step 4 or 5 finds when main moved while the branch was gated: the
# regate's trigger (a refusal only if the regate itself fails).
MAIN_MOVED = "main moved while the branch was gated: regate once"
# The lock that lands take, one at a time, in the directory of the lanes.
LAND_LOCK = ".land.lock"
# Like merge_lane.RED_RECORD, shared state belongs to the host dashboard,
# not a checkout which an author's rebase or a gate refresh can replace.
QUEUE_RECORD = "merge_queue.json"
ANCESTOR = "ancestor"
REVIEW = "review"
PRESUBMIT = "presubmit"
CHECK = "check"
MERGE = "merge"


@contextlib.contextmanager
def queue_transaction(env, batch_size):
    """Read/modify/write admissions under the existing dashboard lock.

    A missing file is Init; corrupt or unreadable state is no answer.
    Loading does not perform Restart: ordinary Enqueue callers must not
    discard another runner's current test or its split level.
    """
    initial = merge_queue.QueueState(batch_size)
    with dashboard_lanes.lock(env):
        path = env.path(QUEUE_RECORD)
        try:
            with open(path, encoding="utf-8") as source:
                record = json.load(source)
        except FileNotFoundError:
            state = initial
        else:
            state = merge_queue.QueueState.from_record(record)
            if state.batch_size != batch_size:
                raise ValueError("persisted merge queue batch size differs")
        yield state
        review_verdict.premerge.write_json(path, state.record())


class StepFailed(Exception):
    """A step failed: `why` is the refusal land prints, `log` the step's log
    whose tail goes under the refusal (None: the step refused before its
    commands wrote anything worth showing)."""

    def __init__(self, number, name, why, log=None):
        super().__init__(why)
        self.number = number
        self.name = name
        self.why = why
        self.log = log


class MainMoved(StepFailed):
    """Step 1, 4 or 5 found origin/main past the branch's base: the one
    failure the regate answers (once at step 1, once under the lock)."""


def gate_dir(lane_dir):
    """The persistent gate checkout beside the lane, `<lane>.gate`: main's
    tip, where every tool land runs lives (F417; foreman.py,
    prepare_gate_checkout, makes it)."""
    return lane_dir + ".gate"


def gate_command(lane_dir, *args):
    """The gate as the docs invoke it, but main's copy: `python3 -I
    <lane>.gate/tools/agents/bazel_gate.py ...`. The pre-merge record names
    the lane-relative command (premerge.COMMAND), not the path run, so the
    record is the same."""
    return tool_command(lane_dir, "bazel_gate.py", *args)


def tool_command(lane_dir, tool, *args):
    """`python3 -I <lane>.gate/tools/agents/TOOL ...`: main's copy of a tool."""
    return ["python3", "-I", os.path.join(
        gate_dir(lane_dir), "tools/agents", tool), *args]


def presubmit_command(lane_dir):
    """Step 3: the pre-merge run with its events shown; the gate writes the
    pre-merge record on the tree it leaves, the lane's, which is the working
    directory (tools/agents/README.md, "The pre-merge record")."""
    return gate_command(lane_dir, "bazel", "test", "--config=presubmit",
                        "//...",
                        "--ui_event_filters=+info,+stdout,+stderr,+fail",
                        "--test_output=errors")


# What merge_lane needs from Bazel, as `bazel run //tools/agents:merge_lane`
# gives it: the binary's runfiles tree (BUILD.bazel: its data and its
# `--test-graph`, `--test-list` and `--pinned-file` arguments, which are
# rlocation paths in that tree), built here and read in place.
MERGE_LANE_TARGET = "//tools/agents:merge_lane"
PINNED_GUIDE = "@google_styleguide//:cppguide.html"
# The runfiles tree beside the binary in bazel-bin, and the paths in it of the
# test graph and list (the main repository is `_main`).
RUNFILES = "tools/agents/merge_lane.runfiles"
TEST_GRAPH = "_main/tools/test_graph"
TEST_LIST = "_main/tools/test_list"


def merge_lane_command(lane_dir, lane, branch, check, graph, tests, pinned):
    """Steps 4 and 5: merge_lane's gates, as a check or as the merge, run as
    plain Python from the gate checkout (main's tip), with the flags that
    `bazel run //tools/agents:merge_lane` would give it."""
    return tool_command(lane_dir, "merge_lane.py",
                        *(["--check"] if check else []),
                        "--lane", lane, "--branch", branch,
                        "--test-graph", graph, "--test-list", tests,
                        "--pinned-file", pinned)


def status_why(returncode):
    """The WHY of a command that did not exit 0. A negative returncode means
    the child was terminated by signal -returncode (the subprocess docs,
    "subprocess.run")."""
    if returncode < 0:
        return "terminated by signal %d" % -returncode
    return "exited with status %d" % returncode


def run_git(lane_dir, log_path, mode, *args, quiet=False):
    """One git command of a step, in the lane, its command line and its
    output (both streams) in the step's log; with `quiet` only the command
    line and stderr (the stdout is a file's text, not a log)."""
    result = subprocess.run(["git", *args], cwd=lane_dir, capture_output=True,
                            text=True, check=False)
    with open(log_path, mode, encoding="utf-8") as log:
        log.write("$ git %s\n%s%s" % (" ".join(args),
                                      "" if quiet else result.stdout,
                                      result.stderr))
    return result


def run_step_command(cwd, log_path, mode, command):
    """A step's command, in `cwd`, both streams into the step's log as
    the command runs (the shell's `>| ... 2>&1`)."""
    with open(log_path, mode, encoding="utf-8") as log:
        log.write("$ %s\n" % " ".join(command))
        log.flush()
        return subprocess.run(command, cwd=cwd, stdout=log,
                              stderr=subprocess.STDOUT, check=False)


def toplevel_and_common_dir(directory, log_path):
    """(the top level, the common git directory) of the repository that
    `directory` is in, as absolute real paths, or None when git says it is in
    none (git-rev-parse(1): --show-toplevel, --git-common-dir)."""
    result = run_git(directory, log_path, "a", "rev-parse",
                     "--path-format=absolute", "--show-toplevel",
                     "--git-common-dir")
    if result.returncode != 0:
        return None
    toplevel, common_dir = result.stdout.split("\n")[:2]
    return os.path.realpath(toplevel), os.path.realpath(common_dir)


def own_worktree_problem(lane_dir, log_path):
    """Why `<lane>.gate` is not a worktree of the lane's own repository, or
    None when it is: a directory whose top level is itself and whose common
    git directory is the lane's. A file or a dangling symlink, a `.git` of
    another repository, or a directory inside some other repository, is not
    ours to check out into."""
    gate = gate_dir(lane_dir)
    if not os.path.isdir(gate):
        return "%s is not a directory" % gate
    ours = toplevel_and_common_dir(lane_dir, log_path)
    theirs = toplevel_and_common_dir(gate, log_path)
    if theirs is None or theirs[0] != os.path.realpath(gate) or (
            theirs[1] != ours[1]):
        return "%s is not a worktree of %s's repository %s" % (
            gate, lane_dir, ours[1])
    return None


def refresh_gate(number, name, lane_dir, log_path, mode):
    """Moves `<lane>.gate` to origin/main, detached and forced, with git
    only (git-worktree(1), git-checkout(1)); makes the worktree when it is
    missing, and refuses one that is not a worktree of the lane's repository.
    The lane's own HEAD, branch and files are never touched: a switch there
    would invalidate its warm Bazel output base. A checkout that cannot be
    moved is no answer and fails the step. (foreman.py,
    prepare_gate_checkout, is a second mover of the same directory.)"""
    gate = gate_dir(lane_dir)
    result = run_git(lane_dir, log_path, mode, "worktree", "prune")
    if result.returncode == 0:
        if os.path.lexists(gate) and not (
                os.path.isdir(gate) and not os.listdir(gate)):
            problem = own_worktree_problem(lane_dir, log_path)
            if problem is not None:
                raise StepFailed(number, name, "cannot move %s to "
                                 "origin/main: %s" % (gate, problem),
                                 log_path)
            result = run_git(gate, log_path, "a", "checkout", "-q", "--force",
                             "--detach", "origin/main")
        else:
            result = run_git(lane_dir, log_path, "a", "worktree", "add", "-q",
                             "--detach", gate, "origin/main")
    if result.returncode != 0:
        raise StepFailed(number, name, "cannot move %s to origin/main: %s" % (
            gate, result.stderr.strip() or status_why(result.returncode)),
            log_path)


def lane_bazel(lane_dir, log_path, *args, capture=False):
    """One Bazel command in the lane (its warm output base), through main's
    bazel_gate.py: (exit status, stdout when `capture`). Stderr goes to the
    step's log; stdout does too unless captured, since `info` and `cquery`
    print the answer there."""
    command = gate_command(lane_dir, "bazel", *args)
    with open(log_path, "a", encoding="utf-8") as log:
        log.write("$ %s\n" % " ".join(command))
        log.flush()
        result = subprocess.run(
            command, cwd=lane_dir, stdout=subprocess.PIPE if capture else log,
            stderr=log, text=True, check=False)
    return result.returncode, (result.stdout or "")


def lane_answer(number, name, lane_dir, log_path, *args):
    """The one line that `bazel ARGS` prints, run in the lane; no line, or a
    failure, is no answer."""
    status, out = lane_bazel(lane_dir, log_path, *args, capture=True)
    if status != 0 or not out.strip():
        raise StepFailed(number, name, "bazel %s: %s" % (
            " ".join(args), status_why(status) if status != 0
            else "printed nothing"), log_path)
    return out.strip().splitlines()[-1]


def merge_lane_inputs(number, name, lane_dir, log_path):
    """(test graph, test list, pinned guide) paths in the runfiles tree of the
    merge_lane binary that Bazel builds in the lane (`bazel build`, `bazel info
    bazel-bin`): the tree `bazel run` would start it in. The pinned guide is
    the `bazel cquery --output=files` answer of its repository without its
    `external/` (an rlocation path), joined with the runfiles tree and not
    with the execution root, whose symlink forest need not hold external
    repositories. A path that is no file is no answer."""
    status, _ = lane_bazel(lane_dir, log_path, "build", MERGE_LANE_TARGET)
    if status != 0:
        raise StepFailed(number, name, "building merge_lane's inputs: %s"
                         % status_why(status), log_path)
    bazel_bin = lane_answer(number, name, lane_dir, log_path, "info",
                            "bazel-bin")
    external = lane_answer(number, name, lane_dir, log_path, "cquery",
                           "--output=files", PINNED_GUIDE)
    runfiles = os.path.join(bazel_bin, RUNFILES)
    paths = (os.path.join(runfiles, TEST_GRAPH),
             os.path.join(runfiles, TEST_LIST),
             os.path.join(runfiles, external[len("external/"):]))
    for path in paths:
        if not os.path.isfile(path):
            raise StepFailed(number, name, "building merge_lane's inputs "
                             "left no file at %s" % path, log_path)
    return paths


ROWS_DIR = followups.FOLLOWUPS_DIR_PATH + "/"


def followups_at(number, name, lane_dir, log_path, rev):
    """(row ids, whether `rev` has the single followups.tsv) at `rev`
    (followups.ids_at); a git failure is a StepFailed
    (docs/rules/process/fail-no-answer.md). The log holds the command
    lines, not the rows."""
    def git(*args):
        result = run_git(lane_dir, log_path, "a", *args, quiet=True)
        if result.returncode != 0:
            raise StepFailed(number, name, "git %s failed: %s" % (
                " ".join(args),
                result.stderr.strip() or status_why(result.returncode)),
                             log_path)
        return result.stdout

    return followups.ids_at(git, rev)


def followups_ids_problem(number, name, lane_dir, log_path, env):
    """Why the followups rows of HEAD may not merge, or None (F524, F853): a
    row origin/main has that HEAD lacks (a stale copy deleted it), the single
    followups.tsv once origin/main has split it into one file per row, an id
    on two rows, or a new row (an id origin/main does not have) whose number
    `dashboard_lanes.py f-number allocate` did not issue. Most authors took
    main's maximum plus one. The register is f_numbers.issued, a file of this
    host's dashboard, so repo_shape, which runs in a sandbox, cannot read it:
    land is where it is checked. The branch that moves the single file's rows
    into files keeps every row, so it passes."""
    old, old_single = followups_at(number, name, lane_dir, log_path,
                                   "origin/main")
    new, new_single = followups_at(number, name, lane_dir, log_path, "HEAD")
    lost = sorted(set(old) - set(new))
    if lost:
        return ("the branch deletes the followups rows %s, which origin/main "
                "has: a stale copy of the rows, or a row removed by hand; "
                "rebase and keep main's rows" % ", ".join(lost))
    if new_single and not old_single:
        return ("the branch has %s, which origin/main split into one file "
                "per row under %s (F853): `git rebase origin/main` in the "
                "lane, and where it stops on the file run `python3 -I "
                "tools/agents/followups.py migrate`, then `git rebase "
                "--continue`" % (followups.OLD_FILE, ROWS_DIR))
    for row in sorted(set(new), key=new.index):
        if new.count(row) > 1:
            return ("%s is on two rows (lines of %s or files of %s): two "
                    "branches took the same number; re-allocate "
                    "the later one with `python3 -I tools/agents/"
                    "dashboard_lanes.py f-number allocate TEXT` and renumber "
                    "its row" % (row, followups.OLD_FILE, ROWS_DIR))
    added = [row for row in new if row not in old]
    if not added:
        return None
    register = env.path(dashboard_lanes.F_ISSUED)
    if not os.path.exists(register):
        return ("the register of issued numbers, %s, is missing: %s is a new "
                "followups row, and land cannot say whether `python3 -I tools/"
                "agents/dashboard_lanes.py f-number allocate TEXT` issued it"
                % (register, added[0]))
    try:
        issued = {"F%d" % n for n in dashboard_lanes.issued_f_numbers(env)}
    except (OSError, ValueError) as error:
        return "the register of issued numbers, %s, cannot be read: %s" % (
            register, error)
    issued |= {"F%d" % n for n in dashboard_lanes.F_SEEDED}
    for row in added:
        if row not in issued:
            return ("the followups row %s was not issued by `python3 -I "
                    "tools/agents/dashboard_lanes.py f-number allocate TEXT`: "
                    "take a number from it, not main's maximum plus one, and "
                    "renumber the row" % row)
    return None


def findings_problem(number, name, lane_dir, log_path):
    """Why the review findings of HEAD may not merge, or None (F854): a
    review file origin/main has that HEAD lacks (a stale copy dropped it), or
    the single review-findings.tsv back on a branch once origin/main has split
    it into one file per review."""

    def listed(rev):
        result = run_git(lane_dir, log_path, "a", "ls-tree", "-r", "-z",
                         "--full-tree", "--name-only", rev, "--",
                         review_findings.REVIEWS_DIR + "/",
                         review_findings.OLD_FILE, quiet=True)
        if result.returncode != 0:
            raise StepFailed(number, name, "git ls-tree %s failed: %s" % (
                rev, result.stderr.strip() or status_why(result.returncode)),
                             log_path)
        return {path for path in result.stdout.split("\0") if path}

    old, new = listed("origin/main"), listed("HEAD")
    prefix = review_findings.REVIEWS_DIR + "/"
    lost = sorted(path[len(prefix):] for path in old - new
                  if path != review_findings.OLD_FILE)
    if lost:
        return ("the branch deletes the review findings %s, which "
                "origin/main has: a stale copy of the findings; rebase and "
                "keep main's reviews" % ", ".join(lost))
    if review_findings.OLD_FILE in new - old:
        return ("the branch has %s, which origin/main split into one file "
                "per review under %s (F854): `git rebase origin/main` in the "
                "lane; where it stops on the file take main's deletion with "
                "`git rm %s`, record the branch's own new rows with "
                "`python3 -I tools/agents/review_findings.py add --step S "
                "--round R --reviewer X --date D` (one review, one file; "
                "tools/agents/README.md, review_findings), then "
                "`git rebase --continue`"
                % (review_findings.OLD_FILE, prefix, review_findings.OLD_FILE))
    return None


def run_ancestor(number, name, lane_dir, log_path, branch, env):
    """Step 1: branch checked out, origin fetched, then origin/main an ancestor
    of HEAD and the tree clean (`git status --porcelain` empty). A tree that is
    not clean is refused. A main that moved is MainMoved: land answers it with
    the regate, and only a regate that fails is a refusal."""
    if not os.path.isdir(lane_dir):
        raise StepFailed(number, name, "no %s at %s"
                         % (os.path.basename(lane_dir), lane_dir))
    os.makedirs(os.path.join(lane_dir, LOG_DIR), exist_ok=True)
    result = run_git(lane_dir, log_path, "w", "symbolic-ref", "--short",
                     "HEAD")
    if result.returncode != 0:
        raise StepFailed(number, name,
                         "HEAD is detached: check out %s in the lane" % branch,
                         log_path)
    head_branch = result.stdout.strip()
    if head_branch != branch:
        raise StepFailed(number, name,
                         "%s is checked out, not %s: check out %s in the lane"
                         % (head_branch, branch, branch), log_path)
    result = run_git(lane_dir, log_path, "a", "fetch", "-q", "origin")
    if result.returncode != 0:
        why = result.stderr.strip() or status_why(result.returncode)
        raise StepFailed(number, name, "git fetch origin failed: %s"
                         % why, log_path)
    result = run_git(lane_dir, log_path, "a", "status", "--porcelain")
    if result.returncode != 0:
        raise StepFailed(number, name, "git status failed: %s"
                         % result.stderr.strip(), log_path)
    if result.stdout.strip():
        raise StepFailed(number, name, "the tree is not clean (git status "
                         "--porcelain is not empty): " + REBASE_ADVICE,
                         log_path)
    # git-merge-base(1), --is-ancestor: exit status 1 says "no", and any
    # other non-zero status is an error of the call, not a "no".
    result = run_git(lane_dir, log_path, "a", "merge-base", "--is-ancestor",
                     "origin/main", "HEAD")
    if result.returncode == 1:
        raise MainMoved(number, name, "origin/main is not an ancestor of "
                        "HEAD: " + REBASE_ADVICE, log_path)
    if result.returncode != 0:
        raise StepFailed(number, name, "git merge-base failed: %s"
                         % result.stderr.strip(), log_path)
    problem = followups_ids_problem(number, name, lane_dir, log_path, env)
    if problem is None:
        problem = findings_problem(number, name, lane_dir, log_path)
    if problem is not None:
        raise StepFailed(number, name, problem, log_path)


def git_out(number, name, lane_dir, log_path, *args):
    """A git command of step 2 or 5 that must succeed; its stdout."""
    result = run_git(lane_dir, log_path, "a", *args)
    if result.returncode != 0:
        raise StepFailed(number, name, "git %s failed: %s" % (
            args[0], result.stderr.strip() or status_why(result.returncode)),
            log_path)
    return result.stdout


def check_earlier_trailers(number, name, lane_dir, log_path, dashboard):
    """Every Reviewed-By trailer of a commit of the branch below the tip is
    one that a record of that commit's tree gives (review_verdict
    .backed_trailers): only land writes them, and only from the records. A
    record of such a tree that cannot be read is no answer and refuses
    (docs/rules/process/fail-no-answer.md)."""
    out = git_out(number, name, lane_dir, log_path, "log", "-z",
                  "--format=%H %T%n%B", "origin/main..HEAD^")
    for entry in filter(None, out.split("\0")):
        ids, _, message = entry.partition("\n")
        commit, _, tree = ids.partition(" ")
        try:
            backed = review_verdict.backed_trailers(dashboard, tree)
        except review_verdict.RecordError as error:
            raise StepFailed(number, name, str(error), log_path)
        for line in review_verdict.reviewed_by(message):
            if line not in backed:
                raise StepFailed(number, name, (
                    "commit %s carries `%s`, which no recorded verdict of "
                    "its tree gives: only land writes Reviewed-By trailers, "
                    "on the tip, from the records; reword the commit "
                    "without it" % (commit[:12], line)), log_path)


def rewrite_tip(number, name, lane_dir, log_path, branch, message,
                trailers):
    """The tip with `message`: the same tree, parents, author and committer
    identity (git-commit-tree(1), which runs no hook), and the branch moved
    to it only if it is still the tip (git-update-ref(1)'s old value).
    Returns (the old tip, the new tip)."""
    out = git_out(number, name, lane_dir, log_path, "log", "-1",
                  "--date=raw", "--format=%H%x00%T%x00%P%x00%an%x00%ae%x00"
                  "%ad%x00%cn%x00%ce", "HEAD")
    tip, tree, parents, *identity = out.rstrip("\n").split("\0")
    environ = dict(os.environ, **dict(zip(
        ("GIT_AUTHOR_NAME", "GIT_AUTHOR_EMAIL", "GIT_AUTHOR_DATE",
         "GIT_COMMITTER_NAME", "GIT_COMMITTER_EMAIL"), identity)))
    command = ["git", "commit-tree", tree]
    for parent in parents.split():
        command += ["-p", parent]
    result = subprocess.run(command + ["-F", "-"], cwd=lane_dir,
                            input=message, capture_output=True, text=True,
                            env=environ, check=False)
    with open(log_path, "a", encoding="utf-8") as log:
        log.write("$ %s\n%s%s" % (" ".join(command + ["-F", "-"]),
                                   result.stdout, result.stderr))
    if result.returncode != 0:
        raise StepFailed(number, name, "git commit-tree failed: %s" % (
            result.stderr.strip() or status_why(result.returncode)),
            log_path)
    new = result.stdout.strip()
    git_out(number, name, lane_dir, log_path, "update-ref", "-m",
            "land: %d Reviewed-By trailers" % len(trailers),
            "refs/heads/" + branch, new, tip)
    return tip, new


def run_review(number, name, lane_dir, log_path, branch, dashboard, stdout):
    """Step 2: a verdict that passes for HEAD's tree, earlier trailers that
    records back, then the tip's trailers from the records. The log is
    truncated first, as the first command of a step writes it."""
    with open(log_path, "w", encoding="utf-8"):
        pass
    count = git_out(number, name, lane_dir, log_path, "rev-list", "--count",
                    "origin/main..HEAD").strip()
    if count == "0":
        raise StepFailed(number, name, "the branch adds no commit to "
                         "origin/main: there is nothing to review or land",
                         log_path)
    head, tree = git_out(number, name, lane_dir, log_path, "rev-parse",
                         "HEAD", "HEAD^{tree}").split()
    problem, trailers = review_verdict.judge(lane_dir, dashboard, head,
                                             "origin/main")
    if problem is not None:
        raise StepFailed(number, name, problem, log_path)
    check_earlier_trailers(number, name, lane_dir, log_path, dashboard)
    raw = git_out(number, name, lane_dir, log_path, "cat-file", "commit",
                  "HEAD")
    message = raw.partition("\n\n")[2]
    try:
        wanted = review_verdict.with_trailers(lane_dir, message, trailers)
    except review_verdict.RecordError as error:
        raise StepFailed(number, name, str(error), log_path)
    for line in trailers:
        stdout.write("land: review: %s\n" % line)
    if wanted == message:
        return
    old, new = rewrite_tip(number, name, lane_dir, log_path, branch, wanted,
                           trailers)
    stdout.write("land: review: the tip is %s, was %s (tree %s kept)\n" % (
        new[:12], old[:12], tree[:12]))


def run_presubmit(number, name, lane_dir, log_path):
    """Step 3: the gate checkout at origin/main, then the presubmit in the
    lane with that checkout's harness; a status other than 0 fails the step,
    and its log carries the reason."""
    refresh_gate(number, name, lane_dir, log_path, "w")
    result = run_step_command(lane_dir, log_path, "a",
                              presubmit_command(lane_dir))
    if result.returncode != 0:
        raise StepFailed(number, name, status_why(result.returncode),
                         log_path)


def run_merge_lane(number, name, lane_dir, log_path, lane, branch, check):
    """merge_lane from the gate checkout, as plain Python, on the inputs that
    Bazel built in the lane. Its stdout and stderr go to the step's log."""
    graph, tests, pinned = merge_lane_inputs(number, name, lane_dir, log_path)
    command = merge_lane_command(lane_dir, lane, branch, check, graph, tests,
                                 pinned)
    result = run_step_command(gate_dir(lane_dir), log_path, "a", command)
    if result.returncode != 0:
        raise StepFailed(number, name, status_why(result.returncode),
                         log_path)


def still_current(number, name, lane_dir, log_path, regated, mode):
    """Fetch and the ancestor test of step 1 again, under the land lock: a
    main that moved since the branch was gated is MainMoved, which the regate
    answers once under the lock; after that regate it is the refusal, as
    one regate under the lock is all there is (only a push that did not
    take the land lock can move main under the lock)."""
    result = run_git(lane_dir, log_path, mode, "fetch", "-q", "origin")
    if result.returncode != 0:
        why = result.stderr.strip() or status_why(result.returncode)
        raise StepFailed(number, name, "git fetch origin failed: %s" % why,
                         log_path)
    result = run_git(lane_dir, log_path, "a", "merge-base", "--is-ancestor",
                     "origin/main", "HEAD")
    if result.returncode == 1:
        if regated:
            raise StepFailed(number, name, "main moved again after the "
                             "regate: " + REBASE_ADVICE, log_path)
        raise MainMoved(number, name, MAIN_MOVED, log_path)
    if result.returncode != 0:
        why = result.stderr.strip() or status_why(result.returncode)
        raise StepFailed(number, name, "git merge-base failed: %s"
                         % why, log_path)


def run_check(number, name, lane_dir, log_path, lane, branch, regated):
    """Step 4, the first under the land lock: main must still be behind the
    branch, then the gate checkout at origin/main, then merge_lane --check
    from it."""
    still_current(number, name, lane_dir, log_path, regated, "w")
    refresh_gate(number, name, lane_dir, log_path, "a")
    run_merge_lane(number, name, lane_dir, log_path, lane, branch, True)


def run_merge(number, name, lane_dir, log_path, lane, branch, regated):
    """Step 5: main must still be behind the branch (it is, with the lock
    held, unless something else pushed), then the gate checkout at
    origin/main again and the merge from it."""
    still_current(number, name, lane_dir, log_path, regated, "w")
    refresh_gate(number, name, lane_dir, log_path, "a")
    run_merge_lane(number, name, lane_dir, log_path, lane, branch, False)


def regate(lane_dir, log_path, dashboard, stdout, number, name):
    """F549: main moved past the branch while it was gated. Rebases the
    branch onto origin/main in the lane (git rebase; the lane's HEAD stays on
    the branch), carries the verdicts of the old tip to the new one
    (review_verdict.rebased_entries: the same patch, every record
    rewritten), and the steps then run again on the new tip. A conflict or a
    record that cannot be carried restores the old tip and fails the step
    that found the move with the reason; records already written stay (they
    are of the new tree, and judged again at merge)."""
    status = git_out(number, name, lane_dir, log_path, "status",
                     "--porcelain")
    if status.strip():
        raise StepFailed(number, name, "regate: the tree is not clean (git "
                         "status --porcelain is not empty): commit or "
                         "discard what changed in the lane, then run land "
                         "again", log_path)
    old = git_out(number, name, lane_dir, log_path, "rev-parse", "HEAD")
    old = old.strip()
    result = run_git(lane_dir, log_path, "a", "rebase", "-q", "origin/main")
    if result.returncode != 0:
        why = result.stderr.strip() or status_why(result.returncode)
        undo = run_git(lane_dir, log_path, "a", "rebase", "--abort")
        if undo.returncode != 0:
            why += "; git rebase --abort failed too: %s" % (
                undo.stderr.strip() or status_why(undo.returncode))
        raise StepFailed(number, name, "regate: rebase onto origin/main "
                         "conflicted: %s: %s" % (why, REBASE_ADVICE),
                         log_path)
    new = git_out(number, name, lane_dir, log_path, "rev-parse",
                  "HEAD").strip()
    try:
        entries = review_verdict.rebased_entries(
            lane_dir, dashboard, new, old, "origin/main",
            review_verdict.premerge.utc_now())
        for entry in entries:
            review_verdict.writable_path(dashboard, entry)
        for entry in entries:
            review_verdict.write_entry(dashboard, entry)
    except (review_verdict.RecordError, OSError) as error:
        why = str(error)
        undo = run_git(lane_dir, log_path, "a", "reset", "-q", "--hard", old)
        if undo.returncode != 0:
            why += ("; git reset --hard %s failed too, the branch is left "
                    "rebased: %s" % (old[:12], undo.stderr.strip()
                                     or status_why(undo.returncode)))
        raise StepFailed(number, name, "regate: the verdicts cannot be "
                         "carried: %s" % why, log_path)
    stdout.write("land: regate: main moved; the branch is rebased, %s was "
                 "%s, %d verdict records carried\n"
                 % (new[:12], old[:12], len(entries)))


def step(number, name, body, stdout, *args):
    """One attempt of one step: its name when it starts, its duration when
    it ends (time.monotonic, for the human; no timeout anywhere)."""
    started = time.monotonic()
    stdout.write("land: step %d (%s) started\n" % (number, name))
    stdout.flush()
    try:
        return body(number, name, *args)
    finally:
        stdout.write("land: step %d (%s) done in %.1fs\n"
                     % (number, name, time.monotonic() - started))
        stdout.flush()


def log_tail(path):
    """The last TAIL_LINES lines of a step's log, for the failure block;
    nothing without a log."""
    if path is None:
        return ""
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            lines = f.read().splitlines()
    except OSError:
        return ""
    if not lines:
        return ""
    return "\n".join(lines[-TAIL_LINES:]) + "\n"


def log_text(path):
    """The `merged ...` line the spec says to print on success, isolated
    from Bazel build noise and the `$ command` headers land wrote."""
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            for line in f.read().splitlines():
                if line.startswith("merged "):
                    return line
    except OSError:
        return ""
    return ""


def hand_over(lane_dir, log_path, argv, stdout, reexec):
    """Makes sure this process is main's land (F474). land and the
    review_verdict.py it imports judge the branch, so a branch that edits them
    must not land itself by its own copy: the entry point is the gate
    checkout's land.py, and after step 1's fetch GATE is moved to origin/main
    and that land.py replaces this process when it is not this file or when
    the SELF_FILES there are not the bytes this process started on. The
    copy that comes up finds them the same and goes on. A gate that cannot
    be moved, or that has no land.py, fails step 1: the branch's own code
    goes no further."""
    refresh_gate(1, ANCESTOR, lane_dir, log_path, "a")
    tools = os.path.join(gate_dir(lane_dir), "tools/agents")
    main_land = os.path.join(tools, "land.py")
    if not os.path.isfile(main_land):
        raise StepFailed(1, ANCESTOR, "%s has no land.py: main's land is "
                         "the one that lands" % gate_dir(lane_dir), log_path)
    if os.path.realpath(main_land) == os.path.realpath(__file__) and (
            read_sources(tools) == STARTED_WITH):
        return
    stdout.flush()
    reexec("python3", ["python3", "-I", main_land, *argv])


def same_land_as_main(lane_dir, moved):
    """Whether, with GATE moved to origin/main, the SELF_FILES there are the
    bytes this process started on (F474). Called under the land lock, where the
    hand-over cannot exec."""
    refresh_gate(moved.number, moved.name, lane_dir, moved.log, "a")
    tools = os.path.join(gate_dir(lane_dir), "tools/agents")
    return read_sources(tools) == STARTED_WITH


def presubmit_steps(env, lane_dir, branch, stdout):
    """Steps 2 and 3, outside the land lock: the review and the presubmit,
    the long part of a land (102 s with the Bazel cache warm, 647 s cold:
    the land runs of 2026-11-07,
    docs/plan/notes/land-lock-evidence-2026-11-07.md)."""
    review_log = os.path.join(lane_dir, STEP_LOG % REVIEW)
    presubmit_log = os.path.join(lane_dir, STEP_LOG % PRESUBMIT)
    step(2, REVIEW, run_review, stdout, lane_dir, review_log, branch,
         env.dashboard_dir, stdout)
    step(3, PRESUBMIT, run_presubmit, stdout, lane_dir, presubmit_log)


def locked_steps(lane_dir, lane, branch, stdout, regated):
    """Steps 4 and 5, under the land lock: the check against the main of now,
    and the merge. The logs are the lane's, a later pass replacing an earlier
    one's."""
    check_log = os.path.join(lane_dir, STEP_LOG % CHECK)
    merge_log = os.path.join(lane_dir, STEP_LOG % MERGE)
    step(4, CHECK, run_check, stdout, lane_dir, check_log, lane, branch,
         regated)
    step(5, MERGE, run_merge, stdout, lane_dir, merge_log, lane, branch,
         regated)


def lock_path(env):
    """The land lock: one file for all the lanes of the host."""
    return os.path.join(env.lanes_root, LAND_LOCK)


@contextlib.contextmanager
def land_lock(env, stdout, flock):
    """Holds the land lock until the caller leaves the with block. Lands
    check and merge one at a time, from the check against the main of now to
    the merge (the presubmit runs outside it): a land that has passed its
    checks must not lose to another land, whose merge moves main and voids
    them (Main, messages 588 and 589, 2026-11-07). It is flock(2), so it
    goes with the process, SIGKILL included; a land that finds it taken says
    so and waits for it.
    https://man7.org/linux/man-pages/man2/flock.2.html
    Prints how long it was held, to measure what the lock costs.
    """
    os.makedirs(env.lanes_root, exist_ok=True)
    with open(lock_path(env), "a", encoding="utf-8") as handle:
        try:
            flock(handle.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            stdout.write("land: waiting for the land lock: another land "
                         "runs\n")
            stdout.flush()
            flock(handle.fileno(), fcntl.LOCK_EX)
        held = time.monotonic()
        try:
            yield
        finally:
            stdout.write("land: held the land lock for %.1fs\n"
                         % (time.monotonic() - held))


def land(env, lane, branch, stdout, stderr, argv=(), reexec=os.execvp,
         flock=fcntl.flock, dry_run=False):
    """The five steps in order (2 to 5 again after a regate); 0, or 1 at the
    first failure. A main that moved before step 1 passed is the regate too.
    The land lock is held from the check of step 4 to the merge."""
    lane_dir = os.path.join(env.lanes_root, "lane-" + lane)
    ancestor_log = os.path.join(lane_dir, STEP_LOG % ANCESTOR)
    merge_log = os.path.join(lane_dir, STEP_LOG % MERGE)
    try:
        if dry_run:
            # F867: the checks of step 1 and nothing else, for a branch not
            # yet reviewed: no regate, no rewrite, no presubmit, no merge.
            # It sits above the try below on purpose: that try answers
            # MainMoved with the hand over and a rebase of the branch, which
            # a dry run must not do, so a moved main is its refusal.
            step(1, ANCESTOR, run_ancestor, stdout, lane_dir, ancestor_log,
                 branch, env)
            stdout.write("land: dry run: step 1 passed; the review, the "
                         "presubmit and the merge were not run\n")
            return 0
        try:
            step(1, ANCESTOR, run_ancestor, stdout, lane_dir, ancestor_log,
                 branch, env)
        except MainMoved:
            # Step 1 has fetched: main's land.py does the rebase and the
            # carrying of the verdicts, not a copy this process started on.
            hand_over(lane_dir, ancestor_log, argv, stdout, reexec)
            regate(lane_dir, ancestor_log, env.dashboard_dir, stdout, 1,
                   ANCESTOR)
            step(1, ANCESTOR, run_ancestor, stdout, lane_dir, ancestor_log,
                 branch, env)
        hand_over(lane_dir, ancestor_log, argv, stdout, reexec)
        presubmit_steps(env, lane_dir, branch, stdout)
        changed = None
        with land_lock(env, stdout, flock):
            try:
                locked_steps(lane_dir, lane, branch, stdout, False)
            except MainMoved as moved:
                if not same_land_as_main(lane_dir, moved):
                    # An exec would drop the lock: hand over after it.
                    changed = moved
                else:
                    # The regate runs the review and the presubmit again,
                    # under the lock: the Bazel cache holds what the rebase
                    # left as it was. It reports as the step that found the
                    # move.
                    regate(lane_dir, moved.log, env.dashboard_dir, stdout,
                           moved.number, moved.name)
                    presubmit_steps(env, lane_dir, branch, stdout)
                    locked_steps(lane_dir, lane, branch, stdout, True)
        if changed is not None:
            hand_over(lane_dir, changed.log, argv, stdout, reexec)
            raise StepFailed(changed.number, changed.name, "main's land is "
                             "the one this process started on again (it "
                             "changed and changed back while the lock was "
                             "held): run land again", changed.log)
    except StepFailed as failed:
        stderr.write("land: step %d (%s) failed: %s\n"
                     % (failed.number, failed.name, failed.why))
        tail = log_tail(failed.log)
        if tail:
            stderr.write(tail)
        return 1
    merged = log_text(merge_log)
    if merged:
        stdout.write(merged + "\n")
    return 0


def main(argv, env=None, stdout=sys.stdout, stderr=sys.stderr,
         reexec=os.execvp, flock=fcntl.flock):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--lane", required=True, help="the lane's number")
    parser.add_argument("--branch", required=True, help="the step branch")
    parser.add_argument("--dry-run", action="store_true",
                        help="run step 1 only, and change nothing")
    args = parser.parse_args(argv)
    env = env or dashboard_lanes.Env.from_environ(os.environ)
    return land(env, args.lane, args.branch, stdout, stderr, argv, reexec,
                flock, args.dry_run)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
