# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The diff-coverage check as one command:

  bazel run //tools/diff_coverage:check -- --base=REV [--head=REV]
      [--lcov=PATH] [--exemptions=PATH] [--prefix=P]...

Every line and branch the commits REV..HEAD add or touch has a hit in the
coverage report, or is listed in docs/coverage.md (diff_coverage_check.py has
the rules and the output). The command finds both inputs itself and writes
nothing into the source tree, nor anywhere else: the diff is `git diff -U0`
(the flags CI has always used) read from a pipe, the report is read where it
is, and the cut of the report (.github/ci/filter_lcov.sh, the filter of
coverage.sh; a report that is already cut is unchanged) is read from a pipe
too. The tree it checks can be read-only.

The added lines that change no behaviour are no changed lines
(//tools:unchanged_lines, which UNCHANGED_LINES names: the check's own runfile
under `bazel run`; without it every added line is judged). The history gate
asks the same tool for the files it judges.

The workspace is BUILD_WORKSPACE_DIRECTORY, which `bazel run` sets
(https://bazel.build/docs/user-manual#running-executables), or --workspace.
A relative --lcov is relative to BUILD_WORKING_DIRECTORY, where `bazel run`
was run: the program itself starts in its runfiles.

--lcov defaults to the combined report of the last `bazel coverage` run,
<workspace>/bazel-coverage-out/_coverage/_coverage_report.dat: the link that
tools/agents/bazel_gate.py gives the output path of coverage's own output base.
bazel-out is never read: it is where every other command builds, and a report
there is an old one. A caller that has a report elsewhere passes it.
--exemptions defaults to docs/coverage.md of the workspace.

Exits 0 when nothing is uncovered, 1 when something is, 2 when no verdict can
be made (no workspace, no report, git failed, an input cannot be read).
"""

import argparse
import os
import subprocess
import sys

import coverage_diff
import diff_coverage_check

# The diff CI makes. The algorithm is named because a user's diff.algorithm
# must not change which lines are checked (git-diff(1), --diff-algorithm).
# https://git-scm.com/docs/git-diff#Documentation/git-diff.txt---diff-algorithmpatienceminimalhistogrammyers
DIFF_COMMAND = ("git", "-c", "core.quotepath=off", "diff",
                "--diff-algorithm=myers", "-U0", "--no-color", "--no-ext-diff")
FILTER_SCRIPT = os.path.join(".github", "ci", "filter_lcov.sh")
DEFAULT_REPORT = os.path.join("bazel-coverage-out", "_coverage",
                              "_coverage_report.dat")
DEFAULT_EXEMPTIONS = os.path.join("docs", "coverage.md")


class NoVerdict(Exception):
    """The check cannot be made; the message says why."""


def run(command, cwd, environ, what):
    try:
        done = subprocess.run(
            command, cwd=cwd, env=environ, capture_output=True, check=False)
    except OSError as error:
        raise NoVerdict("%s: %s" % (what, error)) from None
    if done.returncode != 0:
        raise NoVerdict("%s failed: %s" % (
            what,
            done.stderr.decode("utf-8", "replace").strip()))
    return done.stdout.decode("utf-8", "replace")


def git_diff(workspace, base, head, environ):
    """The `git diff -U0` of base..head as CI makes it, as text."""
    if base.startswith("-") or head.startswith("-"):
        raise NoVerdict("a revision cannot start with -: %r" %
                        (base if base.startswith("-") else head))
    # Reading a diff must not take the index lock of a tree that is in use
    # (git(1), ENVIRONMENT VARIABLES: GIT_OPTIONAL_LOCKS false "will prevent
    # `git status` from refreshing the index as a side effect").
    return run(list(DIFF_COMMAND) + [base, head, "--"], workspace,
               {**environ, "GIT_OPTIONAL_LOCKS": "0"}, "git diff")


def cut_report(workspace, report, environ):
    """The text of the report cut as coverage.sh cuts it."""
    script = os.path.join(workspace, FILTER_SCRIPT)
    if not os.path.exists(report):
        raise NoVerdict(
            "no coverage report at %s: run `bazel coverage` first, or give "
            "--lcov=PATH" % report)
    return run(["bash", script, report], workspace, environ, FILTER_SCRIPT)


def main(argv, environ=None, out=sys.stdout):
    environ = dict(os.environ if environ is None else environ)
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--base", required=True,
                        help="the commit before the change")
    parser.add_argument("--head", default="HEAD")
    parser.add_argument("--lcov", help="the combined coverage report")
    parser.add_argument("--exemptions")
    parser.add_argument("--workspace")
    parser.add_argument("--prefix", action="append", default=[],
                        help="check files under this path (repeatable)")
    try:
        args = parser.parse_args(argv)
    except SystemExit as e:
        return 2 if e.code else 0
    prefixes = tuple(args.prefix) or diff_coverage_check.DEFAULT_PREFIXES

    try:
        workspace = args.workspace or environ.get("BUILD_WORKSPACE_DIRECTORY")
        if not workspace:
            raise NoVerdict(
                "no workspace: run it with `bazel run`, which sets "
                "BUILD_WORKSPACE_DIRECTORY, or give --workspace=DIR")
        lcov = args.lcov
        if lcov is None:
            lcov = os.path.join(workspace, DEFAULT_REPORT)
        elif not os.path.isabs(lcov):
            lcov = os.path.join(
                environ.get("BUILD_WORKING_DIRECTORY") or workspace, lcov)
        exemptions = args.exemptions or os.path.join(
            workspace, DEFAULT_EXEMPTIONS)
        diff = git_diff(workspace, args.base, args.head, environ)
        report = cut_report(workspace, lcov, environ)
        coverage = diff_coverage_check.parsed_text(
            report, coverage_diff.parse, lcov)
        changed = diff_coverage_check.parsed_text(
            diff, diff_coverage_check.changed_lines, "git diff")
        rules = diff_coverage_check.parsed(
            exemptions, diff_coverage_check.load_exemptions)
        tool = environ.get("UNCHANGED_LINES")
        if tool:
            rows = run([os.path.abspath(tool), "--workspace=" + workspace,
                        "--base=" + args.base, "--head=" + args.head],
                       workspace, environ, "unchanged_lines")
            changed = diff_coverage_check.drop_unchanged(changed, rows)
    except (NoVerdict, ValueError) as e:
        print("diff_coverage: %s" % e, file=out)
        return 2
    return diff_coverage_check.verdict(coverage, changed, rules, prefixes, out)
