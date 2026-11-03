#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Land a lane's step branch: review, presubmit, check, merge, once each.

    python3 -I tools/agents/bazel_gate.py bazel run //tools/agents:land \\
        -- --lane N --branch BRANCH
    python3 -I tools/agents/land.py --lane N --branch BRANCH   # direct Python

Run from the foreman's lane checkout with the branch checked out. The steps
run in `lanes/lane-N`, the checkout `--lane` names, one attempt each, no
retries, stopping at the first failure with

    land: step K (NAME) failed: WHY

and the last 20 lines of that step's log (`.review/land-NAME.log`, both
streams, truncated, as `>| .review/land-NAME.log 2>&1` writes it), exit 1:

1. ancestor: `git fetch -q origin`, then origin/main must be an ancestor of
   HEAD and the tree clean (`git status --porcelain` empty); else it names
   "rebase onto origin/main in the lane and run land again" -- land NEVER
   rebases; a rebase is the foreman's decision.
2. review: the branch adds a commit to origin/main, and the review verdicts
   recorded for the tree of HEAD pass (review_verdict.judge, which merge_lane
   runs again in steps 4 and 5; a step merges after its review,
   docs/rules/process/step-review.md); a Reviewed-By
   trailer of an earlier commit of the branch is one a record of that
   commit's tree gives. Then the tip is rewritten with the trailers of the
   records, its tree, parents, author and committer kept, unless it already
   carries exactly those (tools/agents/README.md, "review_verdict").
3. presubmit: `python3 -I tools/agents/bazel_gate.py bazel test
   --config=presubmit //... --ui_event_filters=+info,+stdout,+stderr,+fail
   --test_output=errors`; the gate writes the pre-merge record
   (tools/agents/README.md, "The pre-merge record").
4. check: the same through `bazel run //tools/agents:merge_lane -- --check
   --lane N --branch BRANCH`, every reason a merge would be refused.
   When the branch edits a gating tool, merge_lane refuses as "is not
   main's" (F218, docs/rules/process/merge-through-merge-lane.md) and
   land adds the way past: the presubmit already passed (the record
   exists), so the check and the merge are owed from a checkout at
   main's tip, naming this run's lane and branch.
5. merge: first the ancestor test of step 1 again, no fetch, so that a main
   that moved while the presubmit ran is refused here ("main moved: rebase
   and run land again"); then the merge command, the same without --check,
   and land prints merge_lane's `merged BRANCH ... a..b` line and exits 0.

Each step prints its name when it starts and its duration when it ends
(time.monotonic, for the human; no timeout anywhere). The runner is dumb on
purpose: no model calls, no polling, no loops, and it never pushes, rebases
or resets -- the merge itself is merge_lane's, which never pushes either.
Its one write to the branch is the tip's message in step 2.
"""

import argparse
import os
import subprocess
import sys
import time

# python3 -I leaves the script's directory off sys.path:
# https://docs.python.org/3/using/cmdline.html#cmdoption-I
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dashboard_lanes  # noqa: E402
import review_verdict  # noqa: E402

# The steps' logs, in the lane: both streams of a step's commands, truncated
# at the step's first command and appended after, which is what the shell's
# `>|` (write, clobbering) and `2>&1` do for the one-command steps.
LOG_DIR = ".review"
STEP_LOG = os.path.join(LOG_DIR, "land-%s.log")
# The tail a failed step prints: the land spec's "the last 20 lines of that
# step's log".
TAIL_LINES = 20
# The advice every step-1 refusal names; land NEVER rebases, a rebase is the
# foreman's decision.
REBASE_ADVICE = "rebase onto origin/main in the lane and run land again"
# The re-check's refusal (step 5).
MAIN_MOVED = "main moved: rebase and run land again"
# The marker of the step-4 refusal that means the branch edited a gating
# tool (F218, docs/rules/process/merge-through-merge-lane.md): the check
# ran from the branch's copy of the gate, so its verdict is void.
GATE_REFUSAL = "is not main's"

ANCESTOR = "ancestor"
REVIEW = "review"
PRESUBMIT = "presubmit"
CHECK = "check"
MERGE = "merge"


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


def gate_command(*args):
    """The gate as the docs invoke it, from the lane: `python3 -I
    tools/agents/bazel_gate.py ...` names the lane's own copy of the gate,
    the shape premerge.COMMAND records."""
    return ["python3", "-I", "tools/agents/bazel_gate.py", *args]


def presubmit_command():
    """Step 3: the pre-merge run with its events shown; the gate writes the
    pre-merge record on the tree it leaves (tools/agents/README.md, "The
    pre-merge record")."""
    return gate_command("bazel", "test", "--config=presubmit", "//...",
                        "--ui_event_filters=+info,+stdout,+stderr,+fail",
                        "--test_output=errors")


def merge_lane_command(lane, branch, check):
    """Steps 4 and 5: merge_lane's gates, as a check or as the merge."""
    return gate_command("bazel", "run", "//tools/agents:merge_lane", "--",
                        *(["--check"] if check else []),
                        "--lane", lane, "--branch", branch)


def status_why(returncode):
    """The WHY of a command that did not exit 0. A negative returncode means
    the child was terminated by signal -returncode (the subprocess docs,
    "subprocess.run")."""
    if returncode < 0:
        return "terminated by signal %d" % -returncode
    return "exited with status %d" % returncode


def run_git(lane_dir, log_path, mode, *args):
    """One git command of a step, in the lane, its command line and its
    output (both streams) in the step's log."""
    result = subprocess.run(["git", *args], cwd=lane_dir, capture_output=True,
                            text=True, check=False)
    with open(log_path, mode, encoding="utf-8") as log:
        log.write("$ git %s\n%s%s" % (" ".join(args), result.stdout,
                                      result.stderr))
    return result


def run_step_command(lane_dir, log_path, mode, command):
    """A step's command, in the lane, both streams into the step's log as
    the command runs (the shell's `>| ... 2>&1`)."""
    with open(log_path, mode, encoding="utf-8") as log:
        log.write("$ %s\n" % " ".join(command))
        log.flush()
        return subprocess.run(command, cwd=lane_dir, stdout=log,
                              stderr=subprocess.STDOUT, check=False)


def run_ancestor(number, name, lane_dir, log_path, branch):
    """Step 1: branch checked out, origin fetched, then origin/main an ancestor
    of HEAD and the tree clean (`git status --porcelain` empty). A refusal
    names the rebase and changes nothing: land never rebases."""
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
    # git-merge-base(1), --is-ancestor: exit status 1 says "no", and any
    # other non-zero status is an error of the call, not a "no".
    result = run_git(lane_dir, log_path, "a", "merge-base", "--is-ancestor",
                     "origin/main", "HEAD")
    if result.returncode == 1:
        raise StepFailed(number, name, "origin/main is not an ancestor of "
                         "HEAD: " + REBASE_ADVICE, log_path)
    if result.returncode != 0:
        raise StepFailed(number, name, "git merge-base failed: %s"
                         % result.stderr.strip(), log_path)
    result = run_git(lane_dir, log_path, "a", "status", "--porcelain")
    if result.returncode != 0:
        raise StepFailed(number, name, "git status failed: %s"
                         % result.stderr.strip(), log_path)
    if result.stdout.strip():
        raise StepFailed(number, name, "the tree is not clean (git status "
                         "--porcelain is not empty): " + REBASE_ADVICE,
                         log_path)


def git_out(number, name, lane_dir, log_path, *args):
    """A git command of step 2 that must succeed; its stdout."""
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
    records back, then the tip's trailers from the records."""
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


def run_command(number, name, lane_dir, log_path, command):
    """Steps 3 and 4: one command, whose status other than 0 fails the
    step; its log carries the reason."""
    result = run_step_command(lane_dir, log_path, "w", command)
    if result.returncode != 0:
        raise StepFailed(number, name, status_why(result.returncode),
                         log_path)


def run_merge(number, name, lane_dir, log_path, lane, branch):
    """Step 5: the ancestor test of step 1 again, no fetch -- the lane's
    origin/main is whatever the last fetch in it left, so a main that moved
    while the presubmit ran is refused here, with the merge not attempted --
    then the merge itself."""
    result = run_git(lane_dir, log_path, "w", "merge-base", "--is-ancestor",
                     "origin/main", "HEAD")
    if result.returncode == 1:
        raise StepFailed(number, name, MAIN_MOVED, log_path)
    if result.returncode != 0:
        why = result.stderr.strip() or status_why(result.returncode)
        raise StepFailed(number, name, "git merge-base failed: %s"
                         % why, log_path)
    command = merge_lane_command(lane, branch, check=False)
    result = run_step_command(lane_dir, log_path, "a", command)
    if result.returncode != 0:
        raise StepFailed(number, name, status_why(result.returncode),
                         log_path)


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


def gate_refused(log_path):
    """Whether a step's log carries the F218 refusal (GATE_REFUSAL): the
    check ran from the branch's copy of the gate, so its verdict is void
    (docs/rules/process/merge-through-merge-lane.md)."""
    try:
        with open(log_path, encoding="utf-8", errors="replace") as f:
            return GATE_REFUSAL in f.read()
    except OSError:
        return False


def gate_refusal_advice(lane, branch):
    """The way past a step-4 F218 refusal, naming this run's lane and
    branch: the presubmit already passed through land, so the record
    exists, and only the check and the merge are owed, from a checkout
    at main's tip (docs/rules/process/merge-through-merge-lane.md)."""
    return ("presubmit already passed through land (the record exists); "
            "now, from a checkout at main's tip (e.g. a spare lane: `cd "
            "LANE && git switch --detach origin/main`):\n"
            "python3 -I tools/agents/bazel_gate.py bazel run "
            "//tools/agents:merge_lane -- --check --lane %s --branch %s "
            ">| .review/merge-check.log 2>&1\n"
            "then the same without --check for the merge.\n" % (lane, branch))


def land(env, lane, branch, stdout, stderr):
    """The five steps, once each, in order; 0, or 1 at the first failure."""
    lane_dir = os.path.join(env.lanes_root, "lane-" + lane)
    ancestor_log = os.path.join(lane_dir, STEP_LOG % ANCESTOR)
    review_log = os.path.join(lane_dir, STEP_LOG % REVIEW)
    presubmit_log = os.path.join(lane_dir, STEP_LOG % PRESUBMIT)
    check_log = os.path.join(lane_dir, STEP_LOG % CHECK)
    merge_log = os.path.join(lane_dir, STEP_LOG % MERGE)
    try:
        step(1, ANCESTOR, run_ancestor, stdout, lane_dir, ancestor_log,
             branch)
        step(2, REVIEW, run_review, stdout, lane_dir, review_log, branch,
             env.dashboard_dir, stdout)
        step(3, PRESUBMIT, run_command, stdout, lane_dir, presubmit_log,
             presubmit_command())
        step(4, CHECK, run_command, stdout, lane_dir, check_log,
             merge_lane_command(lane, branch, check=True))
        step(5, MERGE, run_merge, stdout, lane_dir, merge_log, lane, branch)
    except StepFailed as failed:
        stderr.write("land: step %d (%s) failed: %s\n"
                     % (failed.number, failed.name, failed.why))
        tail = log_tail(failed.log)
        if tail:
            stderr.write(tail)
        if failed.name == CHECK and failed.log and gate_refused(failed.log):
            stderr.write(gate_refusal_advice(lane, branch))
        return 1
    merged = log_text(merge_log)
    if merged:
        stdout.write(merged + "\n")
    return 0


def main(argv, env=None, stdout=sys.stdout, stderr=sys.stderr):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--lane", required=True, help="the lane's number")
    parser.add_argument("--branch", required=True, help="the step branch")
    args = parser.parse_args(argv)
    env = env or dashboard_lanes.Env.from_environ(os.environ)
    return land(env, args.lane, args.branch, stdout, stderr)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
