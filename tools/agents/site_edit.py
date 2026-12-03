# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Lists the sites of a rule that a mechanical edit fixes.

Plan steps 25.97, 25.97b and 25.97c. A "site" is one finding of a rule, such as
one magic number. An agent that edits a file gets the file's sites from here,
decides each one and edits the file itself.

    site_edit.py sites [--rule R] PATH...       one JSON line per site

Exit codes: 0 done, 1 a problem listed on stderr, 2 usage.

The sites come from the compiler's own report (clang-tidy, the pinned LLVM,
with the build's flags from the style aspect), and a site's function from the
clang-query `function` matcher of tools/style_matchers, so nothing here
parses C++. See tools/agents/README.md, "site_edit".
"""

import argparse
import collections
import dataclasses
import json
import os
import re
import subprocess
import sys

# python3 -I does not put the script's directory on sys.path.
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.dirname(HERE))
import style_checks  # noqa: E402
import style_fix  # noqa: E402

EXIT_OK = 0
EXIT_PROBLEM = 1

# Where clang-query's `function` matcher lives (it lists every function
# definition of ours with its range).
FUNCTION_MATCHER = os.path.join("tools", "style_matchers", "00_functions.query")

PARSE_ERROR_CHECK = "clang-diagnostic-error"
CLANG_QUERY = "clang-query"
CLANG_TIDY = "clang-tidy"

MAGIC_MESSAGE = re.compile(
    r"^(?P<literal>.+) is a magic number; consider replacing it with a named "
    r"constant$")

Rule = collections.namedtuple("Rule", "name check config")
Completed = collections.namedtuple("Completed", "returncode output")


class ToolError(Exception):
    """clang-tidy or clang-query could not answer for a file."""


_MAGIC_CHECK = "cppcoreguidelines-avoid-magic-numbers"

RULES = {
    "magic-numbers": Rule(
        name="magic-numbers",
        check=_MAGIC_CHECK,
        # IgnoredIntegerValues 0;1;2 (russ, 2026-10-20).
        # The header filter is the one the style aspect's macro-usage run
        # uses (tools/style_checks.bzl): findings in our headers count.
        config=json.dumps({
            "Checks": "-*," + _MAGIC_CHECK,
            "HeaderFilterRegex": "^(\\./)?(dcfs|tools|bench|test/qemu/guest)/",
            "CheckOptions": {_MAGIC_CHECK + ".IgnoredIntegerValues": "0;1;2"},
        }),
    ),
}


def workspace_relative(path, workspace):
    """`path` as a workspace-relative path, without `./` or execroot."""
    path = style_checks.normalize(path)
    prefix = workspace.rstrip("/") + "/"
    return path[len(prefix):] if path.startswith(prefix) else path


def read_lines(workspace, relpath):
    with open(os.path.join(workspace, relpath), encoding="utf-8",
              newline="") as f:
        return f.read().splitlines(keepends=True)


def innermost_function(functions, relpath, line, workspace):
    """(first, last, name) of the smallest function of `relpath` holding
    `line`, or None."""
    best = None
    for (path, first, last, name) in functions:
        if workspace_relative(path, workspace) != relpath:
            continue
        if first <= line <= last and (
                best is None or last - first <= best[1] - best[0]):
            best = (first, last, name)
    return best


def sites_of_file(rule, relpath, workspace, execroot, run):
    """The sites clang-tidy reports in a .cc file and in the headers of ours
    that it includes. Raises ToolError."""
    with open(style_fix.flags_file(execroot, relpath), encoding="utf-8") as f:
        flags = style_fix.read_flags(f.read())
    source = os.path.join(workspace, relpath)
    llvm = os.path.join(execroot, style_fix.LLVM)
    tidy = run([os.path.join(llvm, CLANG_TIDY), "--quiet",
                "--config=" + rule.config, source, "--"] + flags, execroot)
    findings, failures = style_checks.parse_tidy(tidy.output)
    # A file clang cannot parse completely has an incomplete report: that is
    # no list of sites. (A parse error is a `clang-diagnostic-error` finding;
    # a fatal one, such as a missing include, is a line parse_tidy rejects.)
    failures += [f.message for f in findings
                 if f.rule == PARSE_ERROR_CHECK]
    if tidy.returncode > 1 or failures:
        raise ToolError("%s: clang-tidy: %s" % (
            relpath, failures[0] if failures else
            "exit %d" % tidy.returncode))
    findings = sorted(
        (workspace_relative(f.file, workspace), f.line, f.col, f.message)
        for f in findings if f.rule == rule.check)
    findings = [f for f in findings if style_checks.OURS.match(f[0])]
    if not findings:
        return []
    query = run([os.path.join(llvm, CLANG_QUERY), "-f",
                 os.path.join(workspace, FUNCTION_MATCHER),
                 "--extra-arg=-fcaret-diagnostics-max-lines=1",
                 "--extra-arg=-fdiagnostics-print-source-range-info",
                 source, "--"] + flags, execroot)
    _, functions, failures = style_checks.parse_query(query.output)
    if query.returncode != 0 or failures:
        raise ToolError("%s: clang-query: %s" % (
            relpath, failures[0] if failures else
            "exit %d" % query.returncode))
    sites = []
    for (path, line, col, message) in findings:
        literal = MAGIC_MESSAGE.match(message).group("literal")
        text = read_lines(workspace, path)[line - 1]
        if text[col - 1:col - 1 + len(literal)] != literal:
            raise ToolError(
                "%s:%d: clang-tidy reports %s at column %d, the source has "
                "%r there" % (path, line, literal, col, text[col - 1:][:20]))
        function = innermost_function(functions, path, line, workspace)
        site = {
            "rule": rule.name, "file": path, "line": line, "column": col,
            "literal": literal, "function": None, "first_line": None,
            "last_line": None, "text": None,
        }
        if function:
            first, last, name = function
            site.update(
                function=name, first_line=first, last_line=last,
                text="".join(read_lines(workspace, path)[first - 1:last]))
        sites.append(site)
    return sites


def cc_files(paths, workspace, run):
    """The .cc files named by `paths`: a file as it is, a directory as the
    .cc files git tracks under it."""
    files = []
    for path in paths:
        path = workspace_relative(path, workspace)
        if not os.path.isdir(os.path.join(workspace, path)):
            files.append(path)
            continue
        listed = run(["git", "ls-files", "-z", "--", path], workspace)
        files += [n for n in listed.output.split("\0") if n.endswith(".cc")]
    return files


def list_sites(rule, paths, workspace, execroot, run):
    """(sites, problems) of `paths`. A header site seen from several .cc
    files is listed once; a header is scanned through the .cc files that
    include it, or by naming it."""
    sites = []
    problems = []
    seen = set()
    for relpath in cc_files(paths, workspace, run):
        try:
            found = sites_of_file(rule, relpath, workspace, execroot, run)
        except ToolError as error:
            problems.append(str(error))
            continue
        except SystemExit as error:
            # style_fix.flags_file exits when the file has no flags file (a
            # target left out of the style aspect) or several.
            problems.append("%s: %s" % (relpath, error.code))
            continue
        for site in found:
            key = (site["file"], site["line"], site["column"])
            if key not in seen:
                seen.add(key)
                sites.append(site)
    return sites, problems


@dataclasses.dataclass
class Env:
    """What the command touches outside its arguments, for the tests to
    replace: processes, the standard streams and the environment."""
    run: object
    stdout: object
    stderr: object
    environ: object


def run_process(argv, cwd):
    result = subprocess.run(
        argv, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        text=True, errors="replace", check=False)
    return Completed(result.returncode, result.stdout)


def real_env():
    return Env(
        run=run_process, stdout=sys.stdout, stderr=sys.stderr,
        environ=os.environ)


def build_parser():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--workspace", help="the checkout (default: the "
                        "current directory, or BUILD_WORKSPACE_DIRECTORY)")
    parser.add_argument("--execroot", help="Bazel's execution root, where "
                        "the style aspect's flags and the pinned LLVM are "
                        "(default: where bazel-out points, one level up)")
    commands = parser.add_subparsers(dest="command", required=True)
    sites = commands.add_parser("sites", help="list the sites of a rule")
    sites.add_argument("--rule", choices=sorted(RULES),
                       default="magic-numbers")
    sites.add_argument("paths", nargs="+", metavar="PATH")
    return parser


def main(argv, env=None):
    env = env or real_env()
    args = build_parser().parse_args(argv)
    workspace = os.path.abspath(
        args.workspace or env.environ.get("BUILD_WORKSPACE_DIRECTORY") or
        os.getcwd())
    execroot = args.execroot or os.path.dirname(
        os.path.realpath(os.path.join(workspace, "bazel-out")))
    sites, problems = list_sites(
        RULES[args.rule], args.paths, workspace, execroot, env.run)
    for problem in problems:
        print("site_edit: %s" % problem, file=env.stderr)
    for site in sites:
        print(json.dumps(site), file=env.stdout)
    return EXIT_PROBLEM if problems else EXIT_OK


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
