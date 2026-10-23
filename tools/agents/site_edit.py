# SPDX-License-Identifier: MIT
"""Feeds one-site mechanical edits to a small local model (plan step 25.97).

A "site" is one finding of a rule that a mechanical edit fixes, such as one
magic number (step 25.72). The model sees one site at a time, closed-book, and
answers with a unified diff of the one function that holds it; the build and
the tests are the check, and a stronger model looks over the batch.

    site_edit.py sites [--rule R] PATH...       one JSON line per site
    site_edit.py prompt SITE                    the closed-book prompt
    site_edit.py apply SITE ANSWER              validate and apply an answer
    site_edit.py run --model M --limit N PATH...   sites, model, apply, ledger
    site_edit.py verify [--base REV]            build and test what changed

SITE and ANSWER are files (`-` is stdin); SITE holds one line of `sites`.
Exit codes: 0 done, 1 a rejected answer or a problem listed on stderr, 2 usage
(verify: also no changed source), anything else is Bazel's status for verify.

The sites come from the compiler's own report (clang-tidy, the pinned LLVM,
with the build's flags from the style aspect), and a site's function from the
clang-query `function` matcher of tools/style_matchers, so nothing here
parses C++. See tools/agents/README.md, "site_edit".
"""

import argparse
import collections
import dataclasses
import datetime
import json
import os
import re
import signal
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
EXIT_USAGE = 2

# The closed-book agent is defined by /tmp/opencode/cli/opencode.json (no
# shell, edits, web or files outside that directory), so the model runs there.
OPENCODE_DIR = "/tmp/opencode/cli"
AGENT = "closed-book"

# One site's wall-clock limit for the model: the orchestrator's dispatch of
# 2026-10-23 (plan step 25.97, 10 minutes). A host-tool timeout, docs/style.md
# 1.11: the model server cannot signal that it is stuck, and it loops on
# prompts it finds open-ended. The limit bounds one site; the site is then
# skipped, never retried.
SITE_TIMEOUT_SECONDS = 600

# Where clang-query's `function` matcher lives (it lists every function
# definition of ours with its range).
FUNCTION_MATCHER = os.path.join("tools", "style_matchers", "00_functions.query")

PARSE_ERROR_CHECK = "clang-diagnostic-error"
CLANG_QUERY = "clang-query"
CLANG_TIDY = "clang-tidy"

HUNK_HEADER = re.compile(r"^@@ -(\d+)(?:,\d+)? \+\d+(?:,\d+)? @@")
MAGIC_MESSAGE = re.compile(
    r"^(?P<literal>.+) is a magic number; consider replacing it with a named "
    r"constant$")

Rule = collections.namedtuple("Rule", "name check config text")
Completed = collections.namedtuple("Completed", "returncode output")
ModelOutcome = collections.namedtuple(
    "ModelOutcome", "returncode stdout stderr timed_out")
Hunk = collections.namedtuple("Hunk", "old_start lines")


class ToolError(Exception):
    """clang-tidy or clang-query could not answer for a file."""


class SiteError(Exception):
    """A site cannot be used as asked."""


class Rejected(Exception):
    """A model's answer is not applied; the message is the reason."""


_MAGIC_CHECK = "cppcoreguidelines-avoid-magic-numbers"

# The rule text is docs/style.md rule-numbers-cite-their-source, shortened.
RULES = {
    "magic-numbers": Rule(
        name="magic-numbers",
        check=_MAGIC_CHECK,
        # Plan step 25.72: IgnoredIntegerValues 0;1;2 (russ, 2026-10-20).
        # The header filter is the one the style aspect's macro-usage run
        # uses (tools/style_checks.bzl): findings in our headers count.
        config=json.dumps({
            "Checks": "-*," + _MAGIC_CHECK,
            "HeaderFilterRegex": "^(\\./)?(dcfs|tools|bench|test/qemu/guest)/",
            "CheckOptions": {_MAGIC_CHECK + ".IgnoredIntegerValues": "0;1;2"},
        }),
        text=(
            "Every bound, limit or size constant says where its value comes "
            "from. The source is a kernel or man-page contract cited at its "
            "source, a measurement, or the maintainer's ruling. \"Headroom\" "
            "is not a source. A number with no source is a defect."),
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


def build_prompt(rule, site):
    """The closed-book prompt for one site."""
    if site["function"] is None:
        raise SiteError("%s:%d: the site has no enclosing function" % (
            site["file"], site["line"]))
    where = "lines %d to %d of %s" % (
        site["first_line"], site["last_line"], site["file"])
    return """\
You are making one mechanical edit to one C++ function. You have no files and
no tools: answer from this prompt alone.

THE RULE (docs/style.md, rule-numbers-cite-their-source):

%(rule)s

THE SITE: %(file)s, line %(line)d, column %(column)d, the literal
`%(literal)s`, in the function %(function)s (%(where)s).
clang-tidy reports it as a magic number.

THE TASK: replace this one literal, and only this one, with a named constant.
Declare the constant inside the function, `constexpr`, named kLikeThis, just
above the first statement that uses it, and put a comment directly above the
declaration that says where the value comes from, following the rule. If the
function does not show where the value comes from, write
`// Source unknown: ` and what the value appears to be; do not invent a
source. Leave every other literal, and everything else in the function,
exactly as it is.

THE FUNCTION (%(where)s):

%(text)s
THE ANSWER: a unified diff of that function and nothing else, with no
explanation and no code fence. It starts with these two lines:

--- a/%(file)s
+++ b/%(file)s

then one or more hunks. Start a hunk with a line `@@ -A,B +C,D @@`, then its
lines: a changed line is `-` followed by the old line and `+` followed by the
new one; every other line is a context line, a space followed by the line,
copied exactly from the function. Take three lines of context where the
function has them. The diff may touch only lines of this function.
""" % {
        "rule": rule.text, "literal": site["literal"], "line": site["line"],
        "column": site["column"], "file": site["file"],
        "function": site["function"], "where": where,
        "text": site["text"] if site["text"].endswith("\n") else
        site["text"] + "\n",
    }


def extract_diff(answer):
    """The lines of the diff in an answer: the first code fence's content if
    there is one, else the whole answer."""
    lines = answer.splitlines()
    fences = [n for n, line in enumerate(lines) if line.startswith("```")]
    if fences:
        end = fences[1] if len(fences) > 1 else len(lines)
        lines = lines[fences[0] + 1:end]
    while lines and not lines[0].strip():
        lines.pop(0)
    while lines and not lines[-1]:
        lines.pop()
    if not lines or not lines[0].startswith("--- "):
        raise Rejected("answer is not a unified diff")
    return lines


def header_path(line):
    """The path of a `--- a/PATH` or `+++ b/PATH` line."""
    path = line[4:].split("\t")[0].strip()
    return path[2:] if path[:2] in ("a/", "b/") else path


def parse_diff(lines):
    """(path, hunks) of a one-file unified diff."""
    if len(lines) < 2 or not lines[1].startswith("+++ "):
        raise Rejected("answer is not a unified diff")
    path = header_path(lines[0])
    hunks = []
    for number, line in enumerate(lines[2:], start=2):
        if (line.startswith("--- ") and number + 1 < len(lines) and
                lines[number + 1].startswith("+++ ")):
            raise Rejected("the diff covers more than one file")
        match = HUNK_HEADER.match(line)
        if match:
            hunks.append(Hunk(int(match.group(1)), []))
        elif line.startswith("@@"):
            raise Rejected("malformed hunk header %r" % line)
        elif not hunks:
            raise Rejected("answer is not a unified diff")
        elif line.startswith("\\"):
            continue
        elif line == "":
            hunks[-1].lines.append((" ", ""))
        elif line[0] in " -+":
            hunks[-1].lines.append((line[0], line[1:]))
        else:
            raise Rejected("malformed hunk line %r" % line)
    if not hunks:
        raise Rejected("answer is not a unified diff")
    return path, hunks


def apply_hunks(body, first_line, hunks):
    """(new body, set of replaced or removed body indexes) of hunks applied by
    their context. The numbers in a hunk header are only a tie-break: a model
    cannot be trusted to count, and the lines decide where a hunk goes."""
    result = []
    removed = set()
    cursor = 0
    for number, hunk in enumerate(hunks, start=1):
        old = [text for kind, text in hunk.lines if kind != "+"]
        if not old:
            raise Rejected("hunk %d has no line to place it by" % number)
        places = [i for i in range(cursor, len(body) - len(old) + 1)
                  if body[i:i + len(old)] == old]
        if not places:
            raise Rejected(
                "hunk %d does not match the function's lines in order" %
                number)
        if len(places) > 1:
            places = [i for i in places if first_line + i == hunk.old_start]
            if len(places) != 1:
                raise Rejected(
                    "hunk %d matches more than one place in the function" %
                    number)
        start = places[0]
        result += body[cursor:start]
        position = start
        for kind, text in hunk.lines:
            if kind == "+":
                result.append(text)
                continue
            if kind == "-":
                removed.add(position)
            else:
                result.append(text)
            position += 1
        cursor = start + len(old)
    return result + body[cursor:], removed


def apply_answer(site, answer, workspace):
    """Applies a model's answer to the site's function, or raises Rejected.
    Only the lines of that function in the site's file change."""
    if site["function"] is None:
        raise Rejected("the site has no enclosing function")
    path, hunks = parse_diff(extract_diff(answer))
    if path != site["file"]:
        raise Rejected("the diff is for %s, the site is in %s" % (
            path, site["file"]))
    lines = read_lines(workspace, site["file"])
    first, last = site["first_line"], site["last_line"]
    current = "".join(lines[first - 1:last])
    if current != site["text"]:
        raise Rejected(
            "%s lines %d to %d changed since the site was listed; list the "
            "sites again" % (site["file"], first, last))
    body, removed = apply_hunks(current.splitlines(), first, hunks)
    if body == current.splitlines():
        raise Rejected("the diff changes nothing")
    if site["line"] - first not in removed:
        raise Rejected("the diff does not change line %d, the site's line" %
                       site["line"])
    new = "\n".join(body) + ("\n" if current.endswith("\n") else "")
    with open(os.path.join(workspace, site["file"]), "w", encoding="utf-8",
              newline="") as f:
        f.write("".join(lines[:first - 1]) + new + "".join(lines[last:]))


def run_model(argv, cwd, timeout):
    """Runs the model command; kills its process group after `timeout`
    seconds (SITE_TIMEOUT_SECONDS: see there for why a timeout is allowed)."""
    try:
        process = subprocess.Popen(
            argv, cwd=cwd, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
            stderr=subprocess.PIPE, text=True, errors="replace",
            start_new_session=True)
    except OSError as error:
        return ModelOutcome(127, "", str(error), False)
    try:
        out, err = process.communicate(timeout=timeout)
    except subprocess.TimeoutExpired:
        os.killpg(process.pid, signal.SIGKILL)
        out, err = process.communicate()
        return ModelOutcome(-signal.SIGKILL, out, err, True)
    return ModelOutcome(process.returncode, out, err, False)


def model_argv(model, prompt):
    return ["opencode", "run", "--agent", AGENT, "--model", model, prompt]


def attempt(rule, site, model, workspace, model_runner, timeout):
    """(outcome, reason) of asking the model for one site."""
    prompt = build_prompt(rule, site)
    result = model_runner(model_argv(model, prompt), OPENCODE_DIR, timeout)
    if result.timed_out:
        return "timeout", "no answer in %g s" % timeout
    if result.returncode != 0:
        tail = result.stderr.strip().splitlines()
        return "model-failed", "exit %d: %s" % (
            result.returncode, tail[-1] if tail else "no error output")
    try:
        apply_answer(site, result.stdout, workspace)
    except Rejected as rejection:
        return "rejected", str(rejection)
    return "applied", ""


def in_work_order(sites):
    """Files in the order first seen, each from its last site up, so that an
    edit never moves a site still to do."""
    files = []
    for site in sites:
        if site["file"] not in files:
            files.append(site["file"])
    return [s for f in files for s in sorted(
        (s for s in sites if s["file"] == f),
        key=lambda s: (s["line"], s["column"]), reverse=True)]


def run_batch(rule, sites, model, limit, workspace, ledger, model_runner,
              now, timeout=SITE_TIMEOUT_SECONDS):
    """Asks the model about sites until `limit` have been tried, applies the
    answers that validate, and appends a row per site to the `ledger` file.
    A timeout, a failed model command or a rejected answer skips the site.
    A site that has no function, or is in a function an applied edit just
    changed, is recorded and not tried (it does not count toward `limit`)."""
    os.makedirs(os.path.dirname(os.path.abspath(ledger)), exist_ok=True)
    rows = []
    edited = set()
    tried = 0
    for site in in_work_order(sites):
        if tried >= limit:
            break
        row = {
            "rule": rule.name, "model": model, "file": site["file"],
            "line": site["line"], "column": site["column"],
            "literal": site["literal"], "function": site["function"],
        }
        if site["function"] is None:
            row.update(outcome="no-function", reason="outside any function")
        elif (site["file"], site["first_line"], site["last_line"]) in edited:
            row.update(outcome="deferred", reason=(
                "same function as an applied edit; list the sites again"))
        else:
            tried += 1
            started = now()
            outcome, reason = attempt(
                rule, site, model, workspace, model_runner, timeout)
            row.update(outcome=outcome, reason=reason)
            if outcome == "applied":
                edited.add((site["file"], site["first_line"],
                            site["last_line"]))
            finished = now()
            row["seconds"] = (finished - started).total_seconds()
            row["time"] = finished.isoformat()
        if "time" not in row:
            row["time"] = now().isoformat()
        rows.append(row)
        with open(ledger, "a", encoding="utf-8") as f:
            f.write(json.dumps(row) + "\n")
    return rows


def default_ledger(rule, environ):
    return os.path.join(
        environ["HOME"], ".cache", "dcfs", "site-edit", rule + ".jsonl")


def packages_of(names, workspace):
    """Bazel labels `//pkg:all` of the packages that hold the C++ sources."""
    labels = set()
    for name in names:
        if not name.endswith((".cc", ".h")):
            continue
        directory = os.path.dirname(name)
        while directory and not os.path.exists(
                os.path.join(workspace, directory, "BUILD.bazel")):
            directory = os.path.dirname(directory)
        labels.add("//%s:all" % directory)
    return sorted(labels)


def verify(base, config, workspace, env):
    """Builds and tests the packages of the C++ files changed since `base`."""
    changed = env.run(["git", "diff", "--name-only", base, "--"], workspace)
    if changed.returncode != 0:
        print("site_edit: git diff failed: %s" % changed.output.strip(),
              file=env.stderr)
        return EXIT_PROBLEM
    labels = packages_of(changed.output.splitlines(), workspace)
    if not labels:
        print("site_edit: no changed C++ source since %s" % base,
              file=env.stderr)
        return EXIT_USAGE
    return env.stream(["bazel", "test", "--config=" + config] + labels,
                      workspace)


@dataclasses.dataclass
class Env:
    """What the commands touch outside their arguments, for the tests to
    replace: processes, the clock, the standard streams and the environment."""
    run: object
    stream: object
    model: object
    now: object
    stdin: object
    stdout: object
    stderr: object
    environ: object


def run_process(argv, cwd):
    result = subprocess.run(
        argv, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        text=True, errors="replace", check=False)
    return Completed(result.returncode, result.stdout)


def stream_process(argv, cwd):
    return subprocess.run(argv, cwd=cwd, check=False).returncode


def real_env():
    return Env(
        run=run_process, stream=stream_process, model=run_model,
        now=lambda: datetime.datetime.now(datetime.timezone.utc),
        stdin=sys.stdin, stdout=sys.stdout, stderr=sys.stderr,
        environ=os.environ)


def read_arg(name, env):
    if name == "-":
        return env.stdin.read()
    with open(name, encoding="utf-8") as f:
        return f.read()


def read_site(name, env):
    return json.loads(read_arg(name, env))


def build_parser():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--workspace", help="the checkout (default: the "
                        "current directory, or BUILD_WORKSPACE_DIRECTORY)")
    parser.add_argument("--execroot", help="Bazel's execution root, where "
                        "the style aspect's flags and the pinned LLVM are "
                        "(default: where bazel-out points, one level up)")
    commands = parser.add_subparsers(dest="command", required=True)

    def add_rule(command):
        command.add_argument("--rule", choices=sorted(RULES),
                             default="magic-numbers")

    sites = commands.add_parser("sites", help="list the sites of a rule")
    add_rule(sites)
    sites.add_argument("paths", nargs="+", metavar="PATH")
    prompt = commands.add_parser("prompt", help="print one site's prompt")
    prompt.add_argument("site", metavar="SITE")
    apply = commands.add_parser("apply", help="validate and apply an answer")
    apply.add_argument("site", metavar="SITE")
    apply.add_argument("answer", metavar="ANSWER")
    run = commands.add_parser("run", help="feed sites to a model")
    add_rule(run)
    run.add_argument("--model", required=True, help="provider/model[#variant]")
    run.add_argument("--limit", required=True, type=int,
                     help="stop after this many sites")
    run.add_argument("--ledger", help="default: %s" % default_ledger(
        "RULE", {"HOME": "~"}))
    run.add_argument("paths", nargs="+", metavar="PATH")
    verify_command = commands.add_parser(
        "verify", help="build and test the packages of the changed files")
    verify_command.add_argument("--base", default="HEAD")
    verify_command.add_argument("--config", default="fast")
    return parser


def main(argv, env=None):
    env = env or real_env()
    args = build_parser().parse_args(argv)
    workspace = os.path.abspath(
        args.workspace or env.environ.get("BUILD_WORKSPACE_DIRECTORY") or
        os.getcwd())
    execroot = args.execroot or os.path.dirname(
        os.path.realpath(os.path.join(workspace, "bazel-out")))
    if args.command == "verify":
        return verify(args.base, args.config, workspace, env)
    if args.command == "prompt":
        site = read_site(args.site, env)
        try:
            print(build_prompt(RULES[site["rule"]], site), file=env.stdout)
        except SiteError as error:
            print("site_edit: %s" % error, file=env.stderr)
            return EXIT_PROBLEM
        return EXIT_OK
    if args.command == "apply":
        site = read_site(args.site, env)
        try:
            apply_answer(site, read_arg(args.answer, env), workspace)
        except Rejected as rejection:
            print("site_edit: rejected: %s" % rejection, file=env.stderr)
            return EXIT_PROBLEM
        print("applied %s:%d" % (site["file"], site["line"]), file=env.stdout)
        return EXIT_OK
    rule = RULES[args.rule]
    sites, problems = list_sites(
        rule, args.paths, workspace, execroot, env.run)
    for problem in problems:
        print("site_edit: %s" % problem, file=env.stderr)
    status = EXIT_PROBLEM if problems else EXIT_OK
    if args.command == "sites":
        for site in sites:
            print(json.dumps(site), file=env.stdout)
        return status
    ledger = args.ledger or default_ledger(rule.name, env.environ)
    rows = run_batch(rule, sites, args.model, args.limit, workspace, ledger,
                     env.model, env.now)
    counts = collections.Counter(row["outcome"] for row in rows)
    print("%s; ledger %s" % (
        ", ".join("%s %d" % (name, counts[name]) for name in (
            "applied", "rejected", "timeout", "model-failed", "no-function",
            "deferred")), ledger), file=env.stdout)
    return status


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
