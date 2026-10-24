# SPDX-License-Identifier: MIT
"""Feeds one-site mechanical edits to a small local model (plan steps 25.97
and 25.97b).

A "site" is one finding of a rule that a mechanical edit fixes, such as one
magic number (step 25.72). A stronger model decides each site (the constant's
name and the comment that cites its source, or that there is no constant or no
source); the small model sees one decided site at a time, closed-book, and
answers with a unified diff of the one function that holds it; the build and
the tests are the check, and a stronger model looks over the batch.

    site_edit.py sites [--rule R] PATH...       one JSON line per site
    site_edit.py decide --limit N PATH...       the decider, decisions ledger
    site_edit.py prompt SITE                    the closed-book prompt
    site_edit.py apply SITE ANSWER              validate and apply an answer
    site_edit.py run --model M --limit N PATH...   sites, model, apply, ledger
    site_edit.py verify [--base REV]            build and test what changed

SITE and ANSWER are files (`-` is stdin); SITE holds one line of `sites`.
Exit codes: 0 done, 1 a rejected answer or a problem listed on stderr, 2 usage
(verify: also no changed source), anything else is Bazel's status for verify;
decide: also model_chain's status when it picks no decider (3 exhausted).

The sites come from the compiler's own report (clang-tidy, the pinned LLVM,
with the build's flags from the style aspect), and a site's function from the
clang-query `function` matcher of tools/style_matchers, so nothing here
parses C++. See tools/agents/README.md, "site_edit".
"""

import argparse
import collections
import dataclasses
import datetime
import io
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
import model_chain  # noqa: E402
import style_checks  # noqa: E402
import style_fix  # noqa: E402

EXIT_OK = 0
EXIT_PROBLEM = 1
EXIT_USAGE = 2

# The closed-book agent is defined by /tmp/opencode/cli/opencode.json (no
# shell, edits, web or files outside that directory), so the model runs there.
OPENCODE_DIR = "/tmp/opencode/cli"
AGENT = "closed-book"
# The decider reads the workspace and edits nothing (the same file defines it),
# and is the first available model of this role's chain.
DECIDER_AGENT = "ro-review"
DECIDER_ROLE = "dcfs-reviewer"

# One site's wall-clock limit for the model: the orchestrator's dispatch of
# 2026-10-23 (10 minutes). A host-tool timeout, docs/style.md
# 1.11: the model server cannot signal that it is stuck, and it loops on
# prompts it finds open-ended. The limit bounds one site for the small model
# and for the decider alike; the site is then skipped, never retried.
SITE_TIMEOUT_SECONDS = 600

# Where clang-query's `function` matcher lives (it lists every function
# definition of ours with its range).
FUNCTION_MATCHER = os.path.join("tools", "style_matchers", "00_functions.query")

PARSE_ERROR_CHECK = "clang-diagnostic-error"
CLANG_QUERY = "clang-query"
CLANG_TIDY = "clang-tidy"

# The decider's answer, line by line (see build_decision_prompt): the name
# line is Google style `kName`, a comment line is `// ` and text.
NAME_ANSWER = re.compile(r"^name: (k[A-Z][A-Za-z0-9]*)$")
# The example of the decider's prompt: an answer that repeats it copied it.
EXAMPLE_NAME = "kName"
EXAMPLE_COMMENT = "// The value and where it comes from."
COMMENT_LINE = re.compile(r"^// \S.*$")
NO_CONSTANT_ANSWER = "no constant: "
NO_SOURCE_ANSWER = "no source: "
HUNK_HEADER = re.compile(r"^@@ -(\d+)(?:,\d+)? \+\d+(?:,\d+)? @@")
MAGIC_MESSAGE = re.compile(
    r"^(?P<literal>.+) is a magic number; consider replacing it with a named "
    r"constant$")

Rule = collections.namedtuple("Rule", "name check config text")
# A decision's kind: "name" (a constant with its comment lines), "no-constant"
# or "no-source" (each with a reason: what is missing), "undecided" (the
# answer did not parse), "timeout" and "decider-failed" (no answer),
# "no-function". The first three are final: the decider is not asked again.
Decision = collections.namedtuple("Decision", "kind name comment reason")
FINAL_DECISIONS = ("name", "no-constant", "no-source")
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
        # IgnoredIntegerValues 0;1;2 (russ, 2026-10-20).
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


def parse_decision(answer):
    """The Decision a decider's answer states; `undecided`, with the reason,
    for anything but one of the three forms below (blank lines around the
    answer do not matter, nothing else does)."""
    lines = [line.rstrip() for line in answer.splitlines()]
    while lines and not lines[0]:
        lines.pop(0)
    while lines and not lines[-1]:
        lines.pop()

    def undecided(reason):
        return Decision("undecided", None, (), reason)

    if not lines:
        return undecided("the answer is empty")
    head, rest = lines[0], lines[1:]
    match = NAME_ANSWER.match(head)
    if match:
        if not rest:
            return undecided("the name has no comment lines below it")
        bad = [line for line in rest if not COMMENT_LINE.match(line)]
        if bad:
            return undecided(
                "%r below the name is not a `// ` comment line" % bad[0])
        if match.group(1) == EXAMPLE_NAME or EXAMPLE_COMMENT in rest:
            return undecided(
                "the answer copied the example of the prompt (%s, %s)" % (
                    EXAMPLE_NAME, EXAMPLE_COMMENT))
        return Decision("name", match.group(1), tuple(rest), "")
    for kind, prefix in (("no-constant", NO_CONSTANT_ANSWER),
                         ("no-source", NO_SOURCE_ANSWER)):
        if head.startswith(prefix):
            if rest or not head[len(prefix):].strip():
                return undecided(
                    "`%s` takes one line with its reason" % prefix.strip())
            return Decision(kind, None, (), head[len(prefix):].strip())
    return undecided(
        "the first line is none of `name: kName`, `%sREASON` and `%sWHAT`" % (
            NO_CONSTANT_ANSWER, NO_SOURCE_ANSWER))


def line_text(site):
    """The text of the site's line, which finds its decision after edits
    moved the line; None for a site outside any function."""
    if site["function"] is None:
        return None
    return site["text"].splitlines()[site["line"] - site["first_line"]]


def decision_row(rule, site, decider, when, decision):
    """The row of the decisions ledger for one site."""
    return {
        "time": when.isoformat(), "rule": rule.name, "decider": decider,
        "file": site["file"], "line": site["line"], "column": site["column"],
        "literal": site["literal"], "function": site["function"],
        "line_text": line_text(site), "decision": decision.kind,
        "name": decision.name, "comment": list(decision.comment),
        "reason": decision.reason,
    }


def find_decision(rows, site):
    """The last row of the decisions ledger for a site: the same file,
    function and literal, on a line with the same text (the line number moves
    with every edit above it), or None."""
    if site["function"] is None:
        return None
    for row in reversed(rows):
        if (row["file"], row["function"], row["literal"],
                row["line_text"]) == (site["file"], site["function"],
                                      site["literal"], line_text(site)):
            return row
    return None


def load_decisions(path):
    if not os.path.exists(path):
        return []
    with open(path, encoding="utf-8") as f:
        return [json.loads(line) for line in f if line.strip()]


def build_decision_prompt(rule, site, workspace):
    """The prompt that asks the decider about one site."""
    if site["function"] is None:
        raise SiteError("%s:%d: the site has no enclosing function" % (
            site["file"], site["line"]))
    where = "lines %d to %d of %s" % (
        site["first_line"], site["last_line"], site["file"])
    return """\
You are deciding how to fix one magic number in a C++ project. You change
nothing: you answer with a decision that a program reads, and a smaller model
then makes the edit from it.

THE RULE (docs/style.md, rule-numbers-cite-their-source):

%(rule)s

THE SITE: %(file)s, line %(line)d, column %(column)d, the literal
`%(literal)s`, in the function %(function)s (%(where)s).
clang-tidy reports it as a magic number.

THE FUNCTION (%(where)s):

%(text)s
THE WORKSPACE is %(workspace)s. You may read any file in it, and search it, to
find where the value comes from: the code around the site, the docs, the
design, the tests, kernel or man-page contracts the code cites.

THE DECISION: answer with exactly one of these three forms, and nothing else:
no explanation before or after, no code fence.

1. The literal needs a named constant and you can cite its source. Answer the
   name, then the comment, one or more lines, each starting with `// `:

name: %(example_name)s
%(example_comment)s

   The name is Google style `kName` (a `k` and CamelCase words) and says what
   the value is, not its number and not how this site uses it. The comment
   states what the value is and cites its source as the rule allows: a kernel
   or man-page contract cited at its source (the file and function, or the
   man page and section), a measurement (where it was taken), or the
   maintainer's ruling (quote the words and the date). "Headroom" is not a
   source.
2. The site needs no constant, for a reason in the code (say what, in one
   line; the maintainer decides whether the rule allows it):

no constant: REASON

3. The value needs a constant but you cannot cite its source from what you
   have read. Say what is missing, in one line:

no source: WHAT IS MISSING

If you cannot point to the source, answer `no source:`; do not invent one. A
comment that cites nothing real is worse than none.
""" % {
        "rule": rule.text, "literal": site["literal"], "line": site["line"],
        "column": site["column"], "file": site["file"],
        "function": site["function"], "where": where,
        "workspace": workspace, "example_name": EXAMPLE_NAME,
        "example_comment": EXAMPLE_COMMENT,
        "text": site["text"] if site["text"].endswith("\n") else
        site["text"] + "\n",
    }


def name_and_comment(decided, site):
    """The name and comment lines of a decisions-ledger row; SiteError if it
    names no constant."""
    if decided["decision"] != "name":
        raise SiteError("%s:%d: the decision has no name (it is %s)" % (
            site["file"], site["line"], decided["decision"]))
    return decided["name"], decided["comment"]


def build_prompt(rule, site, decided):
    """The closed-book prompt for one decided site."""
    if site["function"] is None:
        raise SiteError("%s:%d: the site has no enclosing function" % (
            site["file"], site["line"]))
    name, comment = name_and_comment(decided, site)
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

THE TASK: replace this one literal, and only this one, with the constant
%(name)s. Declare it inside the function, `constexpr`, just above the first
statement that uses it, with exactly this comment directly above the
declaration, copied character for character and indented as the declaration
is:

%(comment)s
The name and the comment are decided: do not change them and do not add to
the comment. Leave every other literal, and everything else in the function,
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
        "function": site["function"], "where": where, "name": name,
        "comment": "".join(line + "\n" for line in comment),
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


def literal_pattern(literal):
    """The literal as a whole token."""
    return re.compile(r"(?<![\w.])%s(?![\w.])" % re.escape(literal))


def check_decision(site, hunks, decided):
    """Raises Rejected unless the lines the diff adds hold the decision: the
    declaration of the name, the comment directly above it, and no literal
    left where the site was."""
    name, comment = name_and_comment(decided, site)
    added = [text for hunk in hunks for kind, text in hunk.lines
             if kind == "+"]
    declaration = re.compile(
        r"\bconstexpr\b[^=;{(]*(?<!\w)%s(?!\w)\s*[={]" % re.escape(name))
    at = next((n for n, text in enumerate(added) if declaration.search(text)),
              None)
    if at is None:
        raise Rejected("the diff does not declare %s (a `constexpr` "
                       "declaration among the lines it adds)" % name)
    if [text.strip() for text in added[max(at - len(comment), 0):at]] != [
            text.strip() for text in comment]:
        raise Rejected(
            "the diff does not hold the comment directly above the "
            "declaration of %s: %s" % (name, " ".join(comment)))
    rest = added[:at - len(comment)] + added[at + 1:]
    literal = literal_pattern(site["literal"])
    if (sum(len(literal.findall(text)) for text in rest) >=
            len(literal.findall(line_text(site)))):
        raise Rejected("the diff still has the literal %s where it was, on "
                       "line %d" % (site["literal"], site["line"]))


def apply_answer(site, answer, workspace, decided):
    """Applies a model's answer to the site's function, or raises Rejected.
    Only the lines of that function in the site's file change; the lines the
    answer adds must hold the decision's comment and declaration."""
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
    try:
        check_decision(site, hunks, decided)
    except SiteError as error:
        raise Rejected(str(error)) from error
    new = "\n".join(body) + ("\n" if current.endswith("\n") else "")
    with open(os.path.join(workspace, site["file"]), "w", encoding="utf-8",
              newline="") as f:
        f.write("".join(lines[:first - 1]) + new + "".join(lines[last:]))


def run_model(argv, cwd, timeout):
    """Runs the model command; kills its process group after `timeout`
    seconds (SITE_TIMEOUT_SECONDS: see there for why a timeout is allowed).
    PWD is `cwd`: `opencode run` sends the caller's directory to its
    background service, which takes it from PWD, and the driver's PWD is its
    own shell's."""
    try:
        process = subprocess.Popen(
            argv, cwd=cwd, env=dict(os.environ, PWD=os.path.abspath(cwd)),
            stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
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


def model_argv(model, prompt, agent=AGENT):
    return ["opencode", "run", "--agent", agent, "--model", model, prompt]


def failure_of(result, timeout, failed):
    """(kind, reason) when the model command gave no answer: kind is
    "timeout", or `failed` for a command that exited non-zero; else None."""
    if result.timed_out:
        return "timeout", "no answer in %g s" % timeout
    if result.returncode != 0:
        tail = result.stderr.strip().splitlines()
        return failed, "exit %d: %s" % (
            result.returncode, tail[-1] if tail else "no error output")
    return None


def attempt(rule, site, decided, model, workspace, model_runner, timeout):
    """(outcome, reason) of asking the model for one site."""
    prompt = build_prompt(rule, site, decided)
    result = model_runner(model_argv(model, prompt), OPENCODE_DIR, timeout)
    failure = failure_of(result, timeout, "model-failed")
    if failure:
        return failure
    try:
        apply_answer(site, result.stdout, workspace, decided)
    except Rejected as rejection:
        return "rejected", str(rejection)
    return "applied", ""


def ask_decider(rule, site, decider, workspace, model_runner, timeout):
    """(Decision, answer) of asking the decider about one site."""
    prompt = build_decision_prompt(rule, site, workspace)
    result = model_runner(
        model_argv(decider, prompt, DECIDER_AGENT), OPENCODE_DIR, timeout)
    failure = failure_of(result, timeout, "decider-failed")
    if failure:
        return Decision(failure[0], None, (), failure[1]), result.stdout
    return parse_decision(result.stdout), result.stdout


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


def append_row(path, row):
    with open(path, "a", encoding="utf-8") as f:
        f.write(json.dumps(row) + "\n")


def run_batch(rule, sites, decisions, model, limit, workspace, ledger,
              model_runner, now, timeout=SITE_TIMEOUT_SECONDS):
    """Asks the model about sites until `limit` have been tried, applies the
    answers that validate, and appends a row per site to the `ledger` file.
    The model is given the name and the comment of the site's decision (a row
    of the decisions ledger). A timeout, a failed model command or a rejected
    answer skips the site. A site that has no function, no decision or one
    with no name, or is in a function an applied edit just changed, is
    recorded and not tried (it does not count toward `limit`)."""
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
        decided = find_decision(decisions, site)
        if site["function"] is None:
            row.update(outcome="no-function", reason="outside any function")
        elif (site["file"], site["first_line"], site["last_line"]) in edited:
            row.update(outcome="deferred", reason=(
                "same function as an applied edit; list the sites again"))
        elif decided is None:
            row.update(outcome="no-decision", reason=(
                "no decision for this site; run decide"))
        elif decided["decision"] != "name":
            row.update(outcome="no-name", reason="the decision is %s: %s" % (
                decided["decision"], decided["reason"]))
        else:
            tried += 1
            started = now()
            outcome, reason = attempt(
                rule, site, decided, model, workspace, model_runner, timeout)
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
        append_row(ledger, row)
    return rows


def decide_batch(rule, sites, decider, limit, workspace, path, model_runner,
                 now, timeout=SITE_TIMEOUT_SECONDS):
    """Asks the decider about sites until `limit` have been asked, and appends
    a decision row per site to the decisions ledger at `path`. A site that
    already has a final decision (a name, no constant, no source) is left as
    it is; one with none, or whose answer did not parse, timed out or failed,
    is asked. A site that has no function is recorded and not asked (it does
    not count toward `limit`). Nothing is retried within a call; the next
    call asks the open sites again."""
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    known = load_decisions(path)
    rows = []
    asked = 0
    for site in in_work_order(sites):
        if asked >= limit:
            break
        if site["function"] is None:
            row = decision_row(rule, site, decider, now(), Decision(
                "no-function", None, (), "outside any function"))
        else:
            earlier = find_decision(known, site)
            if earlier and earlier["decision"] in FINAL_DECISIONS:
                continue
            asked += 1
            started = now()
            decision, answer = ask_decider(
                rule, site, decider, workspace, model_runner, timeout)
            finished = now()
            row = decision_row(rule, site, decider, finished, decision)
            row["seconds"] = (finished - started).total_seconds()
            if decision.kind == "undecided":
                row["answer"] = answer
        rows.append(row)
        append_row(path, row)
    return rows


def default_ledger(rule, environ):
    return os.path.join(
        environ["HOME"], ".cache", "dcfs", "site-edit", rule + ".jsonl")


def default_decisions(rule, environ):
    return os.path.join(
        environ["HOME"], ".cache", "dcfs", "site-edit",
        rule + ".decisions.jsonl")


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


def decision_of(site, path, env):
    """The decision of the decisions ledger for a site with a function; None
    for one without (it has no prompt and no answer to check either).
    Raises SiteError for a site that has no decision."""
    if site["function"] is None:
        return None
    path = path or default_decisions(site["rule"], env.environ)
    decided = find_decision(load_decisions(path), site)
    if decided is None:
        raise SiteError("%s:%d: no decision in %s; run decide" % (
            site["file"], site["line"], path))
    return decided


def pick_decider(env):
    """(model, 0) of the first available model of the decider's chain, or
    (None, status) with model_chain's message on stderr: an exhausted chain
    stops the command, a weaker model is never substituted."""
    out, err = io.StringIO(), io.StringIO()
    status = model_chain.main(
        ["pick", DECIDER_ROLE], out, err, environ=env.environ)
    env.stderr.write(err.getvalue())
    if status != model_chain.EXIT_OK:
        return None, status
    return out.getvalue().splitlines()[0], EXIT_OK


def counts_line(rows, key, names, label, path):
    counts = collections.Counter(row[key] for row in rows)
    return "%s; %s %s" % (
        ", ".join("%s %d" % (name, counts[name]) for name in names), label,
        path)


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

    def add_decisions(command):
        command.add_argument("--decisions", help="the decisions ledger "
                             "(default: %s)" % default_decisions(
                                 "RULE", {"HOME": "~"}))

    sites = commands.add_parser("sites", help="list the sites of a rule")
    add_rule(sites)
    sites.add_argument("paths", nargs="+", metavar="PATH")
    decide = commands.add_parser(
        "decide", help="ask the dcfs-reviewer chain's first model to decide "
        "each site: a name and a cited source, or why not")
    add_rule(decide)
    add_decisions(decide)
    decide.add_argument("--limit", required=True, type=int,
                        help="stop after this many sites")
    decide.add_argument("paths", nargs="+", metavar="PATH")
    prompt = commands.add_parser("prompt", help="print one site's prompt")
    add_decisions(prompt)
    prompt.add_argument("site", metavar="SITE")
    apply = commands.add_parser("apply", help="validate and apply an answer")
    add_decisions(apply)
    apply.add_argument("site", metavar="SITE")
    apply.add_argument("answer", metavar="ANSWER")
    run = commands.add_parser("run", help="feed decided sites to a model")
    add_rule(run)
    add_decisions(run)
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


def decide_command(rule, sites, decider, limit, workspace, decisions, env,
                   status):
    """Runs `decide`, prints its counts and returns `status`."""
    rows = decide_batch(rule, sites, decider, limit, workspace, decisions,
                        env.model, env.now)
    print(counts_line(rows, "decision", (
        "name", "no-constant", "no-source", "undecided", "timeout",
        "decider-failed", "no-function"), "decisions", decisions),
          file=env.stdout)
    return status


def run_command(rule, sites, decisions, model, limit, workspace, ledger, env,
                status):
    """Runs `run`, prints its counts and returns `status`."""
    rows = run_batch(rule, sites, load_decisions(decisions), model, limit,
                     workspace, ledger, env.model, env.now)
    print(counts_line(rows, "outcome", (
        "applied", "rejected", "timeout", "model-failed", "no-function",
        "deferred", "no-decision", "no-name"), "ledger", ledger),
          file=env.stdout)
    return status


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
            decided = decision_of(site, args.decisions, env)
            print(build_prompt(RULES[site["rule"]], site, decided),
                  file=env.stdout)
        except SiteError as error:
            print("site_edit: %s" % error, file=env.stderr)
            return EXIT_PROBLEM
        return EXIT_OK
    if args.command == "apply":
        site = read_site(args.site, env)
        try:
            apply_answer(site, read_arg(args.answer, env), workspace,
                         decision_of(site, args.decisions, env))
        except SiteError as error:
            print("site_edit: %s" % error, file=env.stderr)
            return EXIT_PROBLEM
        except Rejected as rejection:
            print("site_edit: rejected: %s" % rejection, file=env.stderr)
            return EXIT_PROBLEM
        print("applied %s:%d" % (site["file"], site["line"]), file=env.stdout)
        return EXIT_OK
    rule = RULES[args.rule]
    decider = None
    if args.command == "decide":
        decider, status = pick_decider(env)
        if decider is None:
            return status
    sites, problems = list_sites(
        rule, args.paths, workspace, execroot, env.run)
    for problem in problems:
        print("site_edit: %s" % problem, file=env.stderr)
    status = EXIT_PROBLEM if problems else EXIT_OK
    if args.command == "sites":
        for site in sites:
            print(json.dumps(site), file=env.stdout)
        return status
    decisions = args.decisions or default_decisions(rule.name, env.environ)
    if args.command == "decide":
        return decide_command(
            rule, sites, decider, args.limit, workspace, decisions, env,
            status)
    ledger = args.ledger or default_ledger(rule.name, env.environ)
    return run_command(
        rule, sites, decisions, args.model, args.limit, workspace, ledger,
        env, status)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
