# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Verifies a lane clone's stale local branches before anyone deletes them.

Every local branch except the checked-out one, `main` and the `keep/` ones is
`merged` (its tip is an ancestor of the base), `applied` (`git cherry BASE
BRANCH`, git-cherry(1), prints no `+` line: every patch is in the base under
another hash, as after a squash or a rebase) or `unmerged`.

Without --apply it prints `CLASS NAME` per branch and a count line, and
changes nothing. With --apply, for each merged or applied branch it creates
`refs/heads/keep/lane-N/NAME` at the tip (N from the directory name), checks
that the ref resolves to that commit, and only then runs `git branch -D`.
Unmerged branches are never touched. A branch whose keep ref cannot be made
or already names another commit is left alone and exit status is 1.

Only tracked changes make a clone dirty: deleting a branch does not touch the
worktree, and a lane keeps untracked scratch under .review/.

Run `python3 -I tools/agents/stale_branches.py --lane-dir DIR [--base REF]
[--apply]`. It prints names and counts, never file contents.
"""

import argparse
import os
import re
import subprocess
import sys

PROTECTED = ("main",)
KEEP_PREFIX = "keep/"
LANE_RE = re.compile(r"lane-[0-9]+")


class StaleBranchesError(Exception):
    """The run cannot go on; the message is ready to print."""


def git(lane, *args, check=True):
    """Runs git in `lane`; returns (returncode, stdout)."""
    r = subprocess.run(["git", "-C", lane, *args], text=True,
                       stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if check and r.returncode:
        raise StaleBranchesError(
            "git %s failed: %s" % (args[0], r.stderr.strip()))
    return r.returncode, r.stdout.strip()


def classify(lane, base, branch):
    if git(lane, "merge-base", "--is-ancestor", branch, base,
           check=False)[0] == 0:
        return "merged"
    _, cherry = git(lane, "cherry", base, branch)
    if not any(line.startswith("+") for line in cherry.splitlines()):
        return "applied"
    return "unmerged"


def candidates(lane):
    _, names = git(lane, "for-each-ref", "--format=%(refname:short)",
                   "refs/heads")
    _, current = git(lane, "branch", "--show-current")
    return sorted(n for n in names.splitlines()
                  if n != current and n not in PROTECTED
                  and not n.startswith(KEEP_PREFIX))


def keep_and_delete(lane, number, branch):
    """Keeps then deletes `branch`; raises StaleBranchesError if it cannot."""
    _, tip = git(lane, "rev-parse", "--verify", "refs/heads/" + branch)
    ref = "refs/heads/keep/lane-%s/%s" % (number, branch)
    rc, existing = git(lane, "rev-parse", "--verify", "-q", ref, check=False)
    if rc == 0 and existing != tip:
        raise StaleBranchesError(
            "%s: %s already names another commit" % (branch, ref))
    if rc != 0:
        git(lane, "update-ref", ref, tip, "")
    if git(lane, "rev-parse", "--verify", ref)[1] != tip:
        raise StaleBranchesError(
            "%s: %s does not match the tip" % (branch, ref))
    git(lane, "branch", "-D", branch)


def check_repo(lane, base):
    if not os.path.isdir(lane) or git(
            lane, "rev-parse", "--git-dir", check=False)[0] != 0:
        raise StaleBranchesError("%s is not a git repository" % lane)
    if git(lane, "status", "--porcelain", "--untracked-files=no")[1]:
        raise StaleBranchesError("%s has uncommitted changes" % lane)
    if git(lane, "rev-parse", "--verify", "-q", base + "^{commit}",
           check=False)[0] != 0:
        raise StaleBranchesError("base %s does not exist" % base)


def main(argv, stdout=sys.stdout, stderr=sys.stderr):
    parser = argparse.ArgumentParser(prog="stale_branches")
    parser.add_argument("--lane-dir", required=True)
    parser.add_argument("--base", default="origin/main")
    parser.add_argument("--apply", action="store_true")
    args = parser.parse_args(argv)
    lane = args.lane_dir.rstrip("/")
    try:
        check_repo(lane, args.base)
        number = None
        if args.apply:
            name = os.path.basename(os.path.abspath(lane))
            if not LANE_RE.fullmatch(name):
                raise StaleBranchesError(
                    "--apply needs a directory named lane-N, got %s" % name)
            number = name[len("lane-"):]
        classes = {n: classify(lane, args.base, n) for n in candidates(lane)}
    except StaleBranchesError as e:
        stderr.write("stale_branches: %s\n" % e)
        return 1
    for name, cls in classes.items():
        stdout.write("%s %s\n" % (cls, name))
    counts = {c: list(classes.values()).count(c)
              for c in ("merged", "applied", "unmerged")}
    summary = "merged %(merged)d applied %(applied)d unmerged %(unmerged)d" \
        % counts
    status = 0
    if args.apply:
        deleted = 0
        for name, cls in classes.items():
            if cls == "unmerged":
                continue
            try:
                keep_and_delete(lane, number, name)
                deleted += 1
            except StaleBranchesError as e:
                stderr.write("stale_branches: %s\n" % e)
                status = 1
        summary += " deleted %d" % deleted
    stdout.write(summary + "\n")
    return status


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
