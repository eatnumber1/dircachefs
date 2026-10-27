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

The main checkout is the orchestrator's (DCFS_MAIN_REPO, default
~/Sources/dircachefs); a dirty one is refused. Exit status 1 names the
refusal on stderr and leaves main where it was.
"""

import argparse
import os
import subprocess
import sys

# python3 -I leaves the script's directory off sys.path:
# https://docs.python.org/3/using/cmdline.html#cmdoption-I
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dashboard_lanes  # noqa: E402

SUBJECT_GATE = os.path.join(".github", "ci", "commit_subjects.sh")
REPO_SHAPE = os.path.join("tools", "repo_shape.py")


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


def merge_lane(env, lane, branch):
    """Fast-forwards main to lane-LANE's BRANCH; returns the report line."""
    main = env.main_repo
    lane_name = "lane-" + lane
    lane_dir = os.path.join(env.lanes_root, lane_name)
    if not os.path.isdir(lane_dir):
        raise Refusal("no %s at %s" % (lane_name, lane_dir))
    on = git(main, "symbolic-ref", "--short", "HEAD")
    if on != "main":
        raise Refusal("the main checkout is not on main (it is on %s)" % on)
    # Untracked files are no reason: git itself refuses to overwrite them.
    if git(main, "status", "--porcelain", "--untracked-files=no"):
        raise Refusal("the main checkout has uncommitted changes")

    git(main, "fetch", "--quiet", lane_dir, branch)
    tip = git(main, "rev-parse", "FETCH_HEAD")
    old = git(main, "rev-parse", "HEAD")
    if is_ancestor(main, tip, old):
        raise Refusal("nothing to merge: main already has %s" % branch)
    if not is_ancestor(main, old, tip):
        raise Refusal(
            "%s is not a fast-forward of main: rebase it on main in %s "
            "(a cherry-pick would change the hashes in "
            ".git-blame-ignore-revs)" % (branch, lane_name))

    check(main, "commit_subjects.sh", "bash", SUBJECT_GATE,
          "%s..%s" % (old, tip))
    git(main, "merge", "--quiet", "--ff-only", tip)
    try:
        check(main, "repo_shape.py", "python3", "-I", REPO_SHAPE)
    except Refusal:
        # --keep refuses rather than lose a change, and the tree was clean.
        git(main, "reset", "--quiet", "--keep", old)
        raise

    with dashboard_lanes.lock(env):
        dashboard_lanes.lane_state(env, [lane_name, "clear"])
    count = git(main, "rev-list", "--count", "%s..%s" % (old, tip))
    return "merged %s of %s into main: %s..%s (%s commits)" % (
        branch, lane_name, old[:8], tip[:8], count)


def main(argv, env=None, stdout=sys.stdout, stderr=sys.stderr):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--lane", required=True, help="the lane's number")
    parser.add_argument("--branch", required=True, help="the step branch")
    args = parser.parse_args(argv)
    env = env or dashboard_lanes.Env.from_environ(os.environ)
    try:
        stdout.write(merge_lane(env, args.lane, args.branch) + "\n")
    except Refusal as refusal:
        stderr.write("merge_lane: %s\n" % refusal)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
