# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Reads the clang-tidy outputs of //tools:style_checks_test.

//tools:style_checks.bzl runs clang-tidy over our C++ as Bazel actions and
writes `<file>.tidy.txt` per source file. The matchers of
tools/style_matchers/*.query run in the same clang-tidy run, as custom checks
(F4044): `gen_config` makes the configuration from .clang-tidy and the query
files, `//tools/style_matchers:tidy_config` builds it. This module
turns the outputs into findings, each keyed by (file, function, check) -- never
by line, so an edit above a finding does not disturb the list -- and compares
the keys with tools/style_checks_allow.txt:

    path|function|check|count

(for readability-function-cognitive-complexity the last field is the
function's measured complexity, one row per function, so that it can only go
down: see complexity_problems)

The allowlist is the backlog of findings that existed when a check was
switched on. It only shrinks: a key with more findings than its count (or no
line) is a new finding and fails the test; a key with fewer is stale and fails
it too, so whoever fixes a finding takes the line out.

clang-tidy findings are lines `file:line:col: error: message [check]`
(.clang-tidy makes every finding an error), then the source line and the line
of carets. A custom check is named `custom-<rule>` (`custom-banned-std`: rule
`banned_std`) and its message is the name the match binds; the three
diagnostics of the check `function` (tools/style_matchers/00_functions.query)
list every function definition of ours, and `function_listing` reads them
against the sources: the function of a finding is the innermost one whose
range holds its line, named by the identifier before the first `(` of the
definition's first line (`Backing::Open`), or that whole line when there is
none. A finding outside every function is keyed `<file scope>`. A query
clang-tidy rejects prints `... [clang-tidy-config]`, which is a failure.

`assert` is the one matcher that is not a check: what a macro of a system
header expands to is skipped by clang-tidy, so `assert_findings` reads the
sources (rule check_in_production, as the matcher did).

Rules listed in REPORT_ONLY are counted and printed, never failed: one with
too many findings for an allowlist, and door_twin_call, whose reports are the
calls twin_list_problems reads, not faults.

The matcher `unordered_walk` (F3003) reports every walk of an Abseil or std
hash table; its sites in dcfs/ are keyed `path|function(container)|
unordered_walk|count` and compared with tools/unordered_walk_sites.txt, a list
of its own that only shrinks, where each line has a comment above it saying why
the walk's order cannot escape (`unordered_walk_problems`).

The matcher `thin_syscall_twin` (25.57) has an allowlist of its own,
tools/thin_syscall_twin_sites.txt, in the same format: its sites are the calls
of a thin `syscalls::` function that has a `Backing*` twin, made
on dcfs's own descriptors. It only shrinks, and the style allowlist cannot
hold its keys.

Every `NOLINT`, `NOLINTNEXTLINE` and `NOLINTBEGIN` in our sources names its
check(s) in parentheses and carries a reason (25.30, `suppression_problems`):
a deliberate exception is an apology at the site, never a bare suppression.

clang-tidy runs once per file, and .clang-tidy allows cppcoreguidelines-macro-usage
no macro name: the approved ones are in its output too. The allowances of
tools/approved_macros.txt (the names with an allowance field) are applied here:
`read_outputs` drops the macro-usage findings of those names, so a macro that
is not on the list is refused like any new finding. An allowance that no
finding names any more is stale and fails too (25.64, `stale_allowances`):
`macro_names` reads the macro names from the diagnostics of all the outputs,
allowed or not.

A tool that could not parse a file is a failure, and so is a
`clang-diagnostic-*` finding: the file does not compile cleanly under the
flags the build uses.
"""

import collections
import os
import re

import approved_macros

OURS = re.compile(
    r"^(bedrock|dcfs|fusewire|tools|bench|examples|test/qemu|"
    r"third_party/(abseil_tips|debian|"
    r"google_styleguide|linux|llvm|ltp|pynfs|sqlite_src|tcl|xfstests))/")
FILE_SCOPE = "<file scope>"
FUNCTION_RULE = "function"
# The check whose allowlist rows hold the measured value, not a count
# (russ, 2026-12-24): a function listed there may not get worse unseen.
COMPLEXITY_RULE = "readability-function-cognitive-complexity"
COMPLEXITY_RE = re.compile(r"cognitive complexity of (\d+)")
COMPLEXITY_THRESHOLD = 15
COMPLEXITY_RULE_FILE = "docs/rules/style/function-shape-mechanized.md"
THIN_TWIN_RULE = "thin_syscall_twin"
DOOR_CALL_RULE = "door_twin_call"
UNORDERED_RULE = "unordered_walk"
# The tree whose walks are counted: the matcher reports in every tree of OURS
# (its path filter is `ours`, like every matcher's); only dcfs/ is judged.
UNORDERED_SCOPE = ("bedrock/", "dcfs/", "fusewire/")
UNORDERED_ALLOWLIST = "tools/unordered_walk_sites.txt"
UNORDERED_FIX = ("walk a sorted copy (a vector: for (id : SortedKeys(table))), "
                 "or, where the order cannot escape, add a line with its "
                 "reason in the comment directly above to")
THIN_TWIN_FIX = ("call the Backing* twin; a site on dcfs's own descriptors "
                 "is a deliberate edit of")
STYLE_ALLOWLIST = "tools/style_checks_allow.txt"
THIN_TWIN_ALLOWLIST = "tools/thin_syscall_twin_sites.txt"

# Matcher rules that are reported and not enforced: one whose reports are not
# faults but the list of calls twin_list_problems checks (door_twin_call).
# pointer_without_nullability was one too, with too many findings (over 600
# when the others were switched on) for an allowlist; russ ruled the rule
# (2026-10-10) and the list holds the old code to it, a new pointer fails.
REPORT_ONLY = frozenset({"door_twin_call"})

# The matchers (tools/style_matchers/<rule>.query), each with a known-bad and
# a known-good fixture.
MATCHER_RULES = (
    "absent_value_default",
    "adl_hook_not_hidden",
    "backing_access",
    "banned_libc",
    "banned_std",
    "capturing_mutating_lambda",
    "char_pointer_string",
    "check_in_production",
    "const_local_value",
    "context_not_first",
    "dcfs_qualified_inside_dcfs",
    "door_twin_call",
    "exit_after_failed_restore",
    "flags_outside_main",
    "friend_of_testonly",
    "failure_dropped",
    "function_names",
    "function_pointer",
    "happy_path_nested",
    "iterator_pair_algorithm",
    "kept_element_address",
    "nested_dcfs_namespace",
    "optional_ref_argument",
    "pointer_without_nullability",
    "program_output",
    "raw_fd_access",
    "raw_syscall",
    "status_dropped",
    "status_message",
    "static_new_state",
    "status_uninitialized",
    "status_without_builder",
    "switch_exhaustive",
    "syscalls_helper",
    "thin_syscall_twin",
    "top_level_namespace",
    "unordered_walk",
)

TIDY_RE = re.compile(
    r"^(?P<file>[^\s:][^:]*):(?P<line>\d+):(?P<col>\d+): "
    r"(?:warning|error): (?P<message>.*) \[(?P<checks>[^\]]+)\]$")
SOURCE_RE = re.compile(r"^\s*\d+ \|(?P<text>.*)$")
CARET_RE = re.compile(r"^\s*\|(?P<text>.*)$")
# A diagnostic line of clang itself, in either tool's output.
ERROR_RE = re.compile(r": (?:fatal )?error: |^Error while processing")
CALLEE_RE = re.compile(r"((?:operator\W+|~?\w+)(?:::(?:operator\W+|~?\w+))*)\s*\(")


# The exec root of a BuildBuddy executor (--config=remote).
REMOTE_EXEC_ROOT = "/buildbuddy-execroot/"


def normalize(path):
    """The path relative to the workspace: no execroot prefix, no `./`."""
    marker = "execroot/_main/"
    if marker in path:
        path = path.split(marker, 1)[1]
    elif path.startswith(REMOTE_EXEC_ROOT):
        path = path[len(REMOTE_EXEC_ROOT):]
    return path[2:] if path.startswith("./") else path


Finding = collections.namedtuple("Finding", "file line col rule message")


def function_name(first_line):
    """`Backing::Open` for `absl::Status Backing::Open(const Path &p) {`."""
    match = CALLEE_RE.search(first_line)
    return match.group(1) if match else first_line.strip()


# A refusal of the generated configuration (a query clang-tidy cannot parse, a
# command a custom check does not take): it names the check, never a file.
CONFIG_ERROR_RE = re.compile(r"\[clang-tidy-config[,\]]")
CUSTOM_PREFIX = "custom-"
FUNCTION_RULE_KINDS = ("function_with_body", "function_body",
                       "function_bodiless")


def custom_rule(check):
    """`banned_std` for the check `custom-banned-std` (a matcher's file is
    named for its rule, with `_`; a check name has `-`)."""
    return check[len(CUSTOM_PREFIX):].replace("-", "_")


def parse_tidy(text):
    """(findings, failures) of one clang-tidy output.

    A diagnostic of a custom check (tools/style_matchers/<rule>.query, run by
    clang-tidy: tools/style_checks.bzl) is a finding of its rule. Two rules
    are read from the source line and the line of carets clang-tidy prints
    under the diagnostic: door_twin_call (the call's source line) and
    unordered_walk (the table, `container_at`). The function listing
    (rule `function`, see function_listing) keeps the kind of the diagnostic
    and the source line, as `kind:text`."""
    findings = []
    failures = []
    lines = text.splitlines()
    printed = {}   # (file, line, col) -> (source line, caret line) printed
    for number, line in enumerate(lines):
        match = TIDY_RE.match(line)
        if match and normalize(match.group("file")).startswith("/"):
            # Not under any exec root normalize knows: dropping it as
            # "not ours" would make a tool that ran report nothing.
            failures.append(line)
        elif match:
            for check in match.group("checks").split(","):
                if check == "-warnings-as-errors":
                    continue
                message = match.group("message")
                rule = check
                if check.startswith(CUSTOM_PREFIX):
                    rule = custom_rule(check)
                    message = custom_text(
                        rule, message, source_lines(
                            lines, number, printed,
                            (match.group("file"), match.group("line"),
                             match.group("col"))))
                findings.append(
                    Finding(normalize(match.group("file")),
                            int(match.group("line")), int(match.group("col")),
                            rule, message))
        elif ERROR_RE.search(line) or CONFIG_ERROR_RE.search(line):
            failures.append(line)
    return findings, failures


def source_lines(lines, number, printed, where):
    """The source line and the line of carets (what follows their `|`) of
    the diagnostic on `lines[number]`, or None. clang-tidy prints them under
    the first diagnostic of a location only: the later ones at `where` read
    what `printed` kept."""
    source = (SOURCE_RE.match(lines[number + 1])
              if number + 1 < len(lines) else None)
    if source:
        caret = (CARET_RE.match(lines[number + 2])
                 if number + 2 < len(lines) else None)
        printed[where] = (source.group("text"),
                          caret.group("text") if caret else "")
    return printed.get(where)


def custom_text(rule, message, source):
    """What a custom check's finding carries besides its location: for the
    function listing the kind of diagnostic and the source line; for
    door_twin_call the call's source line; for unordered_walk the table
    named under the caret; else nothing. `source` is source_lines'."""
    text, caret = source if source else ("", "")
    if rule == FUNCTION_RULE:
        return "%s:%s" % (message, text)
    if rule == DOOR_CALL_RULE:
        return text
    if rule == UNORDERED_RULE:
        return container_at(text, caret)
    return ""


CONTAINER_RE = re.compile(
    r"[*&(]*(?P<name>[A-Za-z_]\w*(?:(?:\.|->|::)[A-Za-z_]\w*)*)(?P<call>\(\))?")


def container_at(source_text, caret_text):
    """The table a walk names, read from the two lines clang-query printed
    under the match: the source line and the line of `^~~~`, both what
    follows their `|`. The caret stands under the first character of the
    expression, so the name is read from the same offset of the source line
    (its column is not used: the printed line is indented by the tool).
    `ctx.fills.inflight` for `for (auto &x : *ctx.fills.inflight) {`; `?`
    when the expression does not start with a name."""
    at = caret_text.find("^")
    match = CONTAINER_RE.match(source_text[at:]) if at >= 0 else None
    if not match:
        return "?"
    name = match.group("name")
    begun = re.fullmatch(r"(.*)(?:\.|->)c?r?begin", name)
    if match.group("call") and begun:
        return begun.group(1)  # `table.begin()`: the table
    return name + (match.group("call") or "")


def enclosing_function(functions, path, line):
    """The innermost function of `path` whose range holds `line`."""
    best = None
    for (file, first, last, name) in functions:
        if file == path and first <= line <= last:
            if best is None or first >= best[0]:
                best = (first, name)
    return best[1] if best else FILE_SCOPE


MACRO_NAME_RE = re.compile(r"macro '(\w+)'")


def macro_names(text):
    """The macros cppcoreguidelines-macro-usage reports in one clang-tidy
    output, named as the diagnostic names them (25.64)."""
    findings, _ = parse_tidy(text)
    return {MACRO_NAME_RE.search(f.message).group(1) for f in findings
            if f.rule == "cppcoreguidelines-macro-usage" and
            OURS.match(f.file) and MACRO_NAME_RE.search(f.message)}


def allowed_macros(macros_text):
    """The names tools/approved_macros.txt gives an allowance (its fourth
    field): the macros whose cppcoreguidelines-macro-usage findings are not
    findings."""
    return frozenset(e[0] for e in approved_macros.parse(macros_text) if e[3])


def is_allowed_macro(finding, allowed):
    """Whether `finding` is a macro-usage finding of a macro in `allowed`."""
    if finding.rule != "cppcoreguidelines-macro-usage":
        return False
    named = MACRO_NAME_RE.search(finding.message)
    return bool(named) and named.group(1) in allowed


HEADER_ERROR_RE = re.compile(
    r"^(?P<file>[^\s:][^:]*):(?P<line>\d+):(?P<col>\d+): "
    r"(?:fatal )?error: (?P<message>.*)$")
HEADER_FIX = ("this header does not compile alone; fix: include what the "
              "header uses (what the line says is missing), or declare it; "
              "see docs/rules/google/cpp-self-contained-headers.md")


ANY_ERROR_RE = re.compile(r"^(?P<where>[^\s].*?)?:? ?(?:fatal )?error: "
                          r"(?P<message>.*)$")
STATUS_RE = re.compile(r"^status: (?P<status>\d+)$")


def parse_header_of(path):
    """The header a `<package>/_style/<target>/<header>.parse.txt` is the
    parse of."""
    tail = path.split("/_style/", 1)[-1]
    tail = tail.split("/", 1)[-1]
    return normalize(tail[:-len(".parse.txt")] if tail.endswith(
        ".parse.txt") else tail)


def header_failures(text, header):
    """The failures of one `<header>.parse.txt` (tools/style_checks.bzl): the
    header parsed alone by the compiler, which ends the output with its
    status. A zero status is none. Any other outcome is one failure that
    names the header: the first error of ours when there is one, naming the
    line and what the compiler lacks (the ones after it follow from it);
    else the first error line there is (a flag the compiler refuses, an
    error in a header that is not ours); else the status; and an output
    with no status, which means the compiler did not run to its end."""
    lines = text.splitlines()
    status = None
    for line in lines:
        match = STATUS_RE.match(line)
        if match:
            status = int(match.group("status"))
    if status == 0:
        return []
    if status is None:
        return ["%s: the parse of this header left no status, so the "
                "compiler did not run to its end; fix: run the style lint "
                "again, and if it stays, read the output of its StyleParse "
                "action" % header]
    for line in lines:
        match = HEADER_ERROR_RE.match(line)
        if match and OURS.match(normalize(match.group("file"))):
            return ["%s:%s: %s: %s" % (
                normalize(match.group("file")), match.group("line"),
                match.group("message"), HEADER_FIX)]
    for line in lines:
        match = ANY_ERROR_RE.match(line)
        if match:
            return ["%s: the parse of this header failed: %s; fix: include "
                    "what the header uses, in the order it needs, or the "
                    "flag of the style lint is wrong; see "
                    "docs/rules/google/cpp-self-contained-headers.md" %
                    (header, line.strip())]
    return ["%s: the parse of this header ended with status %d and no error "
            "line; fix: read the output of its StyleParse action" %
            (header, status)]


def read_outputs(paths, allowed=frozenset(), sources=None):
    """Findings (deduplicated across the files that include one header),
    the failures, and the functions of ours as (file, first line, last line,
    name), which `sources` ({path: text}) gives their extents
    (function_listing; none without it). cppcoreguidelines-macro-usage
    findings of a macro in `allowed` are dropped (see allowed_macros)."""
    findings = set()
    failures = []
    for path in paths:
        with open(path, encoding="utf-8", errors="replace") as f:
            text = f.read()
        if path.endswith(".parse.txt"):
            failures += header_failures(text, parse_header_of(path))
            continue
        found, bad = parse_tidy(text)
        findings.update(f for f in found if OURS.match(f.file))
        failures += ["%s: %s" % (path, line) for line in bad]
    failures += [
        "%s:%d: %s: the file does not compile cleanly under the build's flags"
        % (f.file, f.line, f.rule)
        for f in findings
        if f.rule.startswith("clang-diagnostic-")
    ]
    functions = function_listing(
        [f for f in findings if f.rule == FUNCTION_RULE], sources or {})
    findings = [f for f in findings
                if not f.rule.startswith("clang-diagnostic-") and
                f.rule != FUNCTION_RULE and
                not is_allowed_macro(f, allowed)]
    return sorted(findings), functions, sorted(failures)


def code_text(text):
    """`text` with the inside of comments, string literals (raw ones too) and
    character literals blanked, newlines kept, so that braces, parentheses
    and names found in it are code."""
    out = list(text)
    size = len(text)

    def blank(first, last):
        for k in range(first, last):
            if out[k] != "\n":
                out[k] = " "

    i = 0
    while i < size:
        two = text[i:i + 2]
        if two == "//":
            end = text.find("\n", i)
            end = size if end < 0 else end
            while end < size and text[end - 1] == "\\":
                more = text.find("\n", end + 1)
                end = size if more < 0 else more
            blank(i, end)
            i = end
        elif two == "/*":
            end = text.find("*/", i + 2)
            end = size if end < 0 else end + 2
            blank(i, end)
            i = end
        elif text[i] == '"':
            raw = (RAW_STRING_RE.match(text, i - 1)
                   if i and text[i - 1] == "R" else None)
            if raw:
                end = text.find(")" + raw.group(1) + '"', i)
                end = size if end < 0 else end + len(raw.group(1)) + 2
            else:
                end = i + 1
                while end < size and text[end] not in '"\n':
                    end += 2 if text[end] == "\\" else 1
                end += 1
            blank(i, end)
            i = end
        elif text[i] == "'" and not (i and (text[i - 1].isalnum() or
                                            text[i - 1] == "_")):
            end = i + 1
            while end < size and text[end] not in "'\n":
                end += 2 if text[end] == "\\" else 1
            blank(i, end + 1)
            i = end + 1
        else:
            i += 1
    return "".join(out)


def _match_close(code, start, opener, closer):
    """The offset of the `closer` that closes the `opener` at `start` in
    `code` (see code_text), or None."""
    depth = 0
    for k in range(start, len(code)):
        if code[k] == opener:
            depth += 1
        elif code[k] == closer:
            depth -= 1
            if depth == 0:
                return k
    return None


def function_listing(findings, sources):
    """{(file, first line, last line, name)} of the functions of ours that the
    findings of rule `function` list (tools/style_matchers/00_functions.query:
    three diagnostics, `function_with_body` at the definition, `function_body`
    at the `{` of its body and `function_bodiless` for `= default` and
    `= delete`), read against `sources` ({path: text}): the name is the
    identifier before the first `(` of the line the definition begins on, the
    last line the one of the `}` that closes the body, found by counting
    braces over the code (code_text). A function whose body is not a `{` where
    the diagnostic points is a macro's (`NAME(...)`: it runs to the `)` that
    closes the invocation) or the compiler's (an implicit one: its line); one
    whose body diagnostic never comes runs to the line before the next function
    of the file. A bodiless one ends on its line (the macro's, if a macro spells
    it)."""
    order = {"function_with_body": 0, "function_body": 1,
             "function_bodiless": 2}
    events = collections.defaultdict(list)
    for f in findings:
        kind, _, text = f.message.partition(":")
        if f.rule == FUNCTION_RULE and kind in order and f.file in sources:
            events[f.file].append((f.line, f.col, order[kind], text))
    listing = set()
    for path, found in sorted(events.items()):
        text = sources[path]
        code = code_text(text)
        starts = [0] + [m.end() for m in re.finditer("\n", text)]
        lines = len(starts)

        def offset(line, col):
            return starts[line - 1] + col - 1 if line <= lines else len(code)

        def line_of(at):
            return code.count("\n", 0, at) + 1

        def macro_end(at):
            """The line of the `)` that closes the macro invocation
            `NAME(` at offset `at`, or None."""
            call = MACRO_CALL_RE.match(code, at) if at < len(code) else None
            close = (_match_close(code, call.end() - 1, "(", ")")
                     if call else None)
            return line_of(close) if close is not None else None

        def declaration_end(at, line):
            """The last line of a definition with no `{` where it begins: a
            macro's (the `)` that closes `NAME(...)`), a compiler-made one's
            (a class: its line) or a `= default;` or `= delete;` (up to its `;`,
            when that is a few lines on)."""
            end = macro_end(at)
            if end is not None:
                return end
            if CLASS_HEAD_RE.match(code, starts[line - 1]):
                return line
            semicolon = code.find(";", at)
            if semicolon >= 0 and line_of(semicolon) <= line + 3:
                return line_of(semicolon)
            return line

        source_lines_of = text.splitlines()

        def named(line, printed):
            """The name of the function whose definition begins on `line`:
            read from the source, else from the printed line."""
            return function_name(source_lines_of[line - 1]
                                 if line <= len(source_lines_of) else printed)

        stack = []
        macro_bodies = []   # (first line, last line) of a macro's invocation
        done = []   # [first, last or None, name, col, has a body]
        for line, col, kind, printed in sorted(set(found)):
            if kind == 0:
                entry = [line, None, named(line, printed), col, False]
                stack.append(entry)
                done.append(entry)
                # A function a macro spells begins at a name in the macro's
                # arguments, after the diagnostic of its body, which is at
                # the macro's name: the invocation holds the definition.
                for body in macro_bodies:
                    if body[0] <= line <= body[1]:
                        entry[1], entry[4] = body[1], True
                        macro_bodies.remove(body)
                        break
            elif kind == 2:
                done.append([line, declaration_end(offset(line, col), line),
                             named(line, printed), col, True])
            else:
                at = offset(line, col)
                close = (_match_close(code, at, "{", "}")
                         if at < len(code) and code[at] == "{" else None)
                # The function this body belongs to: the last one begun
                # before it that has no body yet, or has one the same macro
                # invocation spells (clang-tidy prints one diagnostic for the
                # functions of one location: a TEST_P is two, the generated
                # one and the test's own).
                open_ = []
                for e in reversed(stack[-8:]):
                    if (e[0], e[3]) <= (line, col) and (
                            not e[4] or
                            line <= (macro_end(offset(e[0], e[3])) or e[0])):
                        open_.append(e)
                        break
                if not open_:
                    end = macro_end(at)
                    if end is not None:
                        macro_bodies.append((line, end))
                    continue
                entry = open_[0]
                entry[4] = True
                end = (line_of(close) if close is not None else
                       declaration_end(offset(entry[0], entry[3]), entry[0]))
                entry[1] = max(entry[1] or 0, end)
        firsts = sorted(e[0] for e in done)
        for first, last, name, _col, _ in done:
            if last is None:
                later = [f for f in firsts if f > first]
                last = later[0] - 1 if later else lines
            listing.add((path, first, max(last, first), name))
    return listing


def assert_findings(sources):
    """The findings of rule check_in_production that no compiler or matcher
    sees (tools/style_matchers/check_in_production.query): clang-tidy skips
    what a macro of a system header expands to, and `assert` is one, so the
    sources are read: an include of <cassert> or <assert.h>, or a call
    `assert(` (not `static_assert(`, not `x::assert(`), outside comments and
    strings, in a file of ours that is not a test (`_test.cc`) or under
    testonly/. `sources` is {path: text}."""
    found = []
    for path, text in sorted(sources.items()):
        if not OURS.match(path) or re.search(ASSERT_EXEMPT, path):
            continue
        code = code_text(text)
        for number, line in enumerate(code.splitlines(), 1):
            hit = ASSERT_INCLUDE_RE.search(line) or ASSERT_CALL_RE.search(line)
            if hit:
                found.append(Finding(path, number, hit.start() + 1,
                                     "check_in_production", ""))
    return found


MACRO_CALL_RE = re.compile(r"[A-Za-z_]\w*\s*\(")
CLASS_HEAD_RE = re.compile(
    r"[ \t]*(?:template\s*<[^>\n]*>\s*)?(?:(?:const|static|constexpr|inline|"
    r"typedef)\s+)*(?:class|struct|union)\b")
ASSERT_EXEMPT = r"_test[.]cc$|(^|/)testonly/"
ASSERT_INCLUDE_RE = re.compile(r"^\s*#\s*include\s*<(?:cassert|assert\.h)>")
ASSERT_CALL_RE = re.compile(r"(?<![\w:])assert\s*\(")


def keyed(findings, functions):
    """{(file, function, check): count}."""
    counts = collections.Counter()
    for f in findings:
        if f.rule == COMPLEXITY_RULE:
            continue
        name = enclosing_function(functions, f.file, f.line)
        if f.rule == UNORDERED_RULE:
            if not f.file.startswith(UNORDERED_SCOPE):
                continue
            name = "%s(%s)" % (name, f.message)
        counts[(f.file, name, f.rule)] += 1
    return counts


def allowlist_rows(text):
    """[(file, function, check, last field)] of the lines of an allowlist."""
    rows = []
    for line in text.splitlines():
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        # A function name may hold `|` (operator|), a path and a check not.
        path, rest = line.split("|", 1)
        function, check, last = rest.rsplit("|", 2)
        rows.append((path, function, check, int(last)))
    return rows


def parse_allowlist(text):
    """{(file, function, check): count}, for the lines of the allowlist
    that hold a count (not those of the complexity check)."""
    return {(path, function, check): last
            for path, function, check, last in allowlist_rows(text)
            if check != COMPLEXITY_RULE}


def parse_complexities(text):
    """{(file, function): [value, ...]} (largest first) of the allowlist's
    rows of the complexity check: one row per function, so two functions of
    one name have a row each."""
    rows = {}
    for path, function, check, value in allowlist_rows(text):
        if check == COMPLEXITY_RULE:
            rows.setdefault((path, function), []).append(value)
    return {key: sorted(values, reverse=True) for key, values in rows.items()}


def complexities(findings, functions):
    """{(file, function): [value, ...]} (largest first) of the complexity
    findings, read from clang-tidy's "has cognitive complexity of N"."""
    found = {}
    for f in findings:
        match = COMPLEXITY_RE.search(f.message)
        if f.rule == COMPLEXITY_RULE and match:
            key = (f.file, enclosing_function(functions, f.file, f.line))
            found.setdefault(key, []).append(int(match.group(1)))
    return {key: sorted(values, reverse=True) for key, values in found.items()}


def complexity_row(key, value):
    return "%s|%s|%s|%d" % (key[0], key[1], COMPLEXITY_RULE, value)


def complexity_problems(found, allowed, listname=STYLE_ALLOWLIST,
                        stale_suffixes=("",)):
    """Problems of the complexity rows: a function whose complexity is above
    its row (raised), one with no row (new), a row above the function's now
    or with no function over the threshold (stale). Several functions of one
    name in a file are paired largest to largest."""
    problems = []
    for key in sorted(set(found) | set(allowed)):
        have, rows = found.get(key, []), allowed.get(key, [])
        for value, row in zip(have, rows):
            if value > row:
                problems.append(
                    "raised: %s has cognitive complexity %d, the row says "
                    "%d; fix: break the function up until it is at most %d, "
                    "do not raise the row; see %s" %
                    (complexity_row(key, row)[:-len("|%d" % row)], value, row,
                     COMPLEXITY_THRESHOLD, COMPLEXITY_RULE_FILE))
            elif value < row and key[0].endswith(stale_suffixes):
                problems.append(
                    "stale: %s is now %d: write `%s` in %s (the list only "
                    "shrinks)" % (complexity_row(key, row), value,
                                  complexity_row(key, value), listname))
        for value in have[len(rows):]:
            problems.append(
                "new: %s -- the function is over the threshold of %d and has "
                "no row; fix: break it up, do not add it to %s; see %s" %
                (complexity_row(key, value), COMPLEXITY_THRESHOLD, listname,
                 COMPLEXITY_RULE_FILE))
        if key[0].endswith(stale_suffixes):
            for row in rows[len(have):]:
                problems.append(
                    "stale: %s has no function over the threshold now: "
                    "delete the row in %s (the list only shrinks)" %
                    (complexity_row(key, row), listname))
    return problems


def format_line(key, count):
    return "%s|%s|%s|%d" % (key[0], key[1], key[2], count)


# What to do about a finding of a matcher, and the rule file that says why:
# {matcher: (fix, rule file)}. A matcher not here is read in its query file.
MATCHER_FIXES = {
    "absent_value_default": (
        "say that the value is absent: fail the test, or return an error or "
        "the optional itself; parse with absl::SimpleAtoi and ask its "
        "answer. A missing value is no 0",
        "docs/rules/style/failure-handled.md"),
    "adl_hook_not_hidden": (
        "define the hook inside its class as a hidden friend (`friend void "
        "swap(T &, T &) {...}`), in the class's namespace; not at namespace "
        "scope, not in another file",
        "docs/rules/style/adl-hooks-hidden-friends.md"),
    "context_not_first": (
        "make the `Context &ctx` the first parameter (the protocol-event "
        "scopes take the recorder first, which is the rule's one exception)",
        "docs/rules/style/context-first.md"),
    "failure_dropped": (
        "handle the failure: return it, log it with what is lost "
        "(`dcfs::LogIfFailed(call, \"what is lost\")`), or branch on ok() or "
        "its code (a variable that LogIfFailed was given may then take a "
        "default by `.value_or`)",
        "docs/rules/style/failure-handled.md"),
    "function_pointer": (
        "take an absl::FunctionRef for a callable that is only called within "
        "the call, store an absl::AnyInvocable, and bind a member with "
        "absl::bind_front",
        "docs/rules/style/no-function-pointers.md"),
    "optional_ref_argument": (
        "take absl::optional_ref<const T>, or std::optional<T> by value when "
        "T is trivially copyable and at most two words",
        "docs/rules/style/optional-ref-arguments.md"),
    "program_output": (
        "write program output with absl::PrintF, FPrintF, SNPrintF or "
        "StrFormat, never an iostream or the C printf family (a log line is "
        "LOG)",
        "docs/rules/style/program-output.md"),
    "status_without_builder": (
        "build the status with dcfs::ErrnoToStatus (a failed call) or a "
        "builder of bedrock/status.h (InternalErrorBuilder() and its kin), not "
        "absl::ErrnoToStatus or an absl::...Error function",
        "docs/rules/style/statusbuilder.md"),
    "static_new_state": (
        "make the state a static absl::NoDestructor<State> reached through a "
        "function (or a ::testing::Environment for a resource no test "
        "reads), never a raw `new` pointer",
        "docs/rules/style/suite-wide-test-state.md"),
    "syscalls_helper": (
        "move the helper out of dcfs::syscalls (to dcfs/testonly/ when only "
        "tests use it, or to the file that uses it) and name only thin "
        "wrappers there, in lower case as their manpages",
        "docs/rules/style/syscall-helpers-not-in-syscalls.md"),
    "kept_element_address": (
        "a flat_hash_* or btree_* table moves its elements on an insertion, "
        "so keep no address of one. Use absl::flat_hash_map most of the "
        "time and look the element up again; if the value must keep its "
        "address (not the key), use absl::flat_hash_map<Key, "
        "std::unique_ptr<Value>>; absl::node_hash_map or node_hash_set only "
        "when the key must keep its address too (rare), with a comment "
        "that says why",
        "docs/rules/style/hash-table-choice.md"),
    "switch_exhaustive": (
        "an enum of ours: name every enumerator and write no default (-Wswitch "
        "then refuses a case that is missing); anything else (an enum of "
        "Linux, libc, Abseil, SQLite, an integer, a char): write a default",
        "docs/rules/style/exhaustive-switches.md"),
    "backing_access": (
        "call the Backing* function; a BackingFd is unwrapped only through "
        "BackingAccess, in its holders (bedrock/backing_fd.h)",
        "docs/rules/style/ownership.md"),
    "banned_libc": (
        "parse with absl::SimpleAtoi, SimpleAtod or SimpleHexAtoi for ato*, "
        "strto* and sscanf, and ask the answer; join with absl::StrCat or "
        "StrAppend for strcpy and strcat; split with absl::StrSplit for "
        "strtok",
        "docs/rules/style/banned-libc-strings.md"),
    "banned_std": (
        "use absl::AnyInvocable or absl::FunctionRef for std::function; "
        "for std::unordered_*, std::map and std::set (multi forms too) "
        "absl::flat_hash_map or flat_hash_set unless the order is read, "
        "absl::btree_map or btree_set if it is (flat_hash_map<K, "
        "std::unique_ptr<V>> if values must keep their address, node_hash_* "
        "only if the keys must too; a btree moves its elements as well); "
        "absl::StrCat for std::to_string; absl::SimpleAtoi or SimpleAtod for "
        "std::sto*, which throw and we build with -fno-exceptions (they "
        "differ from the C parses in a sign, trailing text and "
        "overflow: check what the text looks like); a lambda or "
        "absl::bind_front for std::bind; absl::Time and absl::Duration for "
        "std::chrono (never to wait)",
        "docs/rules/style/banned-std-names.md"),
    "capturing_mutating_lambda": (
        "return the value or pass the state as a parameter, instead of "
        "changing a captured variable from a lambda",
        "docs/rules/style/structural-style-checks.md"),
    "char_pointer_string": (
        "use std::string for an owned string and std::string_view for an "
        "unowned one; convert from char * at once at an entry point and "
        "back only at an exit such as bedrock/syscalls.h",
        "docs/rules/style/no-char-pointer-strings.md"),
    "check_in_production": (
        "return a Status (RET_CHECK for an invariant, a static Create for "
        "fallible construction) instead of crashing; a crash needs russ's "
        "review",
        "docs/rules/style/no-intentional-crashes.md"),
    "const_local_value": (
        "drop the const from the local value (const stays on references "
        "and pointers to data owned elsewhere, and on constexpr)",
        "docs/rules/style/locals-non-const.md"),
    "dcfs_qualified_inside_dcfs": (
        "drop the dcfs:: qualifier inside namespace dcfs",
        "docs/rules/style/unqualified-dcfs-names.md"),
    "door_twin_call": (
        "keep the thin calls of the Backing* layer in step with "
        "tools/thin_syscall_twin_sites.txt",
        "docs/rules/style/backing-syscalls-only-in-backing.md"),
    "exit_after_failed_restore": (
        "let ExitAfterFailedCredentialRestore do nothing but log, flush "
        "the log sinks and _Exit",
        "docs/rules/style/no-intentional-crashes.md"),
    "flags_outside_main": (
        "define and read flags only in the source file of a program's "
        "main, and pass the value down as a parameter",
        "docs/rules/style/flags-in-main-only.md"),
    "friend_of_testonly": (
        "expose what the test reads as a feature of the class instead of "
        "befriending a testonly name",
        "docs/rules/style/no-test-peers.md"),
    "function_names": (
        "name the function in CamelCase; only the thin syscall wrappers "
        "keep their lower-case libc names",
        "docs/rules/style/function-names.md"),
    "happy_path_nested": (
        "return the error first, so the success path stays unindented",
        "docs/rules/style/function-shape.md"),
    "iterator_pair_algorithm": (
        "call the absl::c_ algorithm that takes the range, as "
        "absl::c_copy(in, out) for std::copy(in.begin(), in.end(), out)",
        "docs/rules/style/absl-container-algorithms.md"),
    "nested_dcfs_namespace": (
        "put the code in namespace dcfs itself (only dcfs::syscalls and "
        "dcfs::sqlite3 are nested)",
        "docs/rules/style/flat-namespaces.md"),
    "pointer_without_nullability": (
        "mark the pointer absl_nonnull or absl_nullable",
        "docs/rules/style/pointer-nullability.md"),
    "raw_fd_access": (
        "keep the FileDescriptor and pass it on; take its int only inside "
        "the syscall layer (bedrock/fd.*, syscalls*)",
        "docs/rules/style/ownership.md"),
    "raw_syscall": (
        "call the syscalls:: wrapper (Backing* for a backing file, "
        "bedrock/testonly/files.h in a test); add a missing wrapper to "
        "bedrock/syscalls.h, do not work around it",
        "docs/rules/style/no-raw-syscalls.md"),
    "status_dropped": (
        "return the failed Status or put it whole into the message, as "
        "absl::StrCat(what, \": \", status); never fixed text where a "
        "failed Status is in hand",
        "docs/rules/style/status-never-dropped.md"),
    "status_message": (
        "put the whole Status into the message, as "
        "absl::StrCat(what, \": \", status), not status.message(); a "
        "Status that is itself the answer goes through StatusToString",
        "docs/rules/style/status-never-dropped.md"),
    "status_uninitialized": (
        "declare the Status or StatusOr with its initializer, as "
        "absl::Status s = Call();",
        "docs/rules/style/function-shape.md"),
    "thin_syscall_twin": (
        "call the Backing* twin of the thin function",
        "docs/rules/style/backing-syscalls-only-in-backing.md"),
    "top_level_namespace": (
        "put the code in namespace dcfs",
        "docs/rules/style/flat-namespaces.md"),
    "unordered_walk": (
        "sort the walk, or list it with the reason its order cannot reach "
        "I/O, a LOG or a counter in tools/unordered_walk_sites.txt",
        "docs/rules/style/structural-style-checks.md"),
}


def new_way_out(rule):
    """The clause that ends the refusal of a new finding of `rule`: what to
    change, and where the rule is written. A matcher's rule is read in its
    query file, whose header says what it reports; any other rule is a
    clang-tidy check, which .clang-tidy enables or denies."""
    if rule in MATCHER_FIXES:
        fix, rule_file = MATCHER_FIXES[rule]
        return "; fix: %s; see %s" % (fix, rule_file)
    if rule == "cppcoreguidelines-macro-usage":
        return ("; fix: use no new macro: one needs russ's approval, "
                "and is reported instead of added to "
                "tools/approved_macros.txt; see docs/style.md, "
                "macros are discouraged")
    return ("; fix: change the code so the check is satisfied; only where "
            "it cannot, NOLINT(%s) with the reason beside it; see "
            ".clang-tidy and docs/rules/style/structural-style-checks.md"
            % rule)


def compare(counts, allowed, listname=STYLE_ALLOWLIST,
            fix="fix it; do not add it to", stale_suffixes=("",),
            way_out=None):
    """Problems: a key with more findings than allowed, and a stale line.

    `listname` is the allowlist in the messages and `fix` what the writer of a
    new finding does instead of adding a line to it; `way_out(rule)`, if
    given, is the clause that ends that message. Only a line of a file
    that ends with one of `stale_suffixes` can be stale; the empty suffix is
    every file."""
    problems = []
    for key, count in sorted(counts.items()):
        known = allowed.get(key, 0)
        if count > known:
            tail = way_out(key[2]) if way_out else ""
            problems.append("new: %s (%d known) -- %s %s%s" %
                            (format_line(key, count), known, fix, listname,
                             tail))
    for key, known in sorted(allowed.items()):
        if counts.get(key, 0) < known and key[0].endswith(stale_suffixes):
            problems.append(
                "stale: %s now has %d: lower or delete the line in %s (the "
                "list only shrinks)" % (format_line(key, known),
                                        counts.get(key, 0), listname))
    return problems


def split_thin_twin(counts):
    """(the counts of every other rule, those of thin_syscall_twin)."""
    rest = {k: v for k, v in counts.items() if k[2] != THIN_TWIN_RULE}
    thin = {k: v for k, v in counts.items() if k[2] == THIN_TWIN_RULE}
    return rest, thin


def split_unordered_walk(counts):
    """(the counts of every other rule, those of unordered_walk)."""
    rest = {k: v for k, v in counts.items() if k[2] != UNORDERED_RULE}
    walks = {k: v for k, v in counts.items() if k[2] == UNORDERED_RULE}
    return rest, walks


def unordered_walk_problems(text):
    """Problems with the lines of tools/unordered_walk_sites.txt: each data
    line has, directly above it, a comment of at least MIN_REASON_WORDS words
    that says why the walk's order cannot escape. A blank line, the
    `# shrink-only:` marker and another data line end a comment block, so a
    reason is never shared and never the list's own header."""
    problems = []
    reason = []
    for number, line in enumerate(text.splitlines(), 1):
        line = line.strip()
        if not line or line.startswith("# shrink-only:"):
            reason = []
        elif line.startswith("#"):
            reason.append(line)
        else:
            if not has_reason(" ".join(reason)):
                problems.append(
                    "%s:%d: %s has no reason above it; fix: write a comment "
                    "line directly above that says why the order of this "
                    "walk cannot reach I/O, a statement step, a LOG or a "
                    "counter, or sort the walk and delete the line"
                    % (UNORDERED_ALLOWLIST, number, line))
            reason = []
    return problems


def split_report_only(counts):
    enforced = {k: v for k, v in counts.items() if k[2] not in REPORT_ONLY}
    report = {k: v for k, v in counts.items() if k[2] in REPORT_ONLY}
    return enforced, report


HIT_RE = re.compile(r"//\s*HIT(?:\s+([a-z][a-z0-9_-]*))?\s*$")
FIXTURE_RE = re.compile(
    r"^(?:.*/)?(?P<rule>[a-z_]+?)(?:_layer)?"
    r"(?P<kind>_bad|_good|_exempt_test|_exempt)?\.cc$")
# A fixture that must sit at a real file's path, for a matcher that exempts
# by file name: <rule>_paths/dcfs/<name>.cc or <rule>_paths/dcfs/testonly/
# <name>.cc (the BUILD glob names only those). It is checked as a _bad file,
# so its HIT lines are the whole report and a file without any marks is the
# matcher's silence there.
PATHS_FIXTURE_RE = re.compile(
    r"^(?:.*/)?(?P<rule>[a-z_]+)_paths/(?:bedrock|dcfs|dcfs/testonly)/[a-z_]+\.cc$")


def fixture_problems(findings, sources):
    """Problems of the matchers' fixtures against what the tools found.

    `sources` is {path: text} of tools/style_matchers/**/*.cc. A line ending
    in `// HIT` (or `// HIT <check>` in tidy_bad.cc) is a finding of the
    file's rule (or of that check) the tools must report. A *_bad.cc file of a
    matcher must have exactly its marked reports for that rule; a *_good.cc
    or *_exempt*.cc file none of that rule; tidy_good.cc no finding at all;
    tidy_bad.cc at least the marked ones. A file under <rule>_paths/ is
    checked as a _bad file of that rule."""
    found = collections.defaultdict(set)
    for f in findings:
        found[f.file].add((f.line, f.rule))
    problems = []
    for path, text in sorted(sources.items()):
        in_paths = PATHS_FIXTURE_RE.match(path)
        if in_paths:
            rule, kind = in_paths.group("rule"), "_bad"
        else:
            match = FIXTURE_RE.match(path)
            rule, kind = match.group("rule"), match.group("kind") or ""
        marked = set()
        for number, line in enumerate(text.splitlines(), 1):
            hit = HIT_RE.search(line)
            if hit:
                marked.add((number, hit.group(1) or rule))
        actual = found[path]
        if rule == "tidy":
            if kind == "_good":
                problems += ["%s:%d: %s: tidy_good.cc must have no finding; "
                             "fix: change the code so clang-tidy reports "
                             "nothing there" % (path, n, r)
                             for (n, r) in sorted(actual)]
            else:
                problems += ["%s:%d: the fixture marks %s and the tool does "
                             "not report it; fix: make clang-tidy report the "
                             "line (see .clang-tidy), or drop its // HIT mark"
                             % (path, n, r)
                             for (n, r) in sorted(marked - actual)]
            continue
        if rule not in MATCHER_RULES:
            problems.append("%s: no matcher named %s; fix: name the fixture "
                            "after a rule in MATCHER_RULES (tools/style_"
                            "checks.py), or add the rule there with its query"
                            % (path, rule))
            continue
        reports = {(n, r) for (n, r) in actual if r == rule}
        if kind == "_bad":
            problems += ["%s:%d: %s does not report the marked line; fix: make "
                         "tools/style_matchers/%s.query report it, or drop its "
                         "// HIT mark" % (path, n, r, r)
                         for (n, r) in sorted(marked - reports)]
            problems += ["%s:%d: %s reports a line that is not marked; fix: "
                         "mark the line // HIT if the report is right, or "
                         "narrow tools/style_matchers/%s.query"
                         % (path, n, r, r)
                         for (n, r) in sorted(reports - marked)]
        else:
            problems += ["%s:%d: %s reports in a file it must not; fix: change "
                         "the code so the rule does not report it, or narrow "
                         "tools/style_matchers/%s.query"
                         % (path, n, r, r)
                         for (n, r) in sorted(reports)]
    return problems


# The path filter of the matchers: one copy, `let ours` in 00_functions.query
# (the first file of the one clang-query session), spelled as clang-query's
# isExpansionInFileMatching takes it: OURS with `(^|/)` for `^`. Every matcher
# says `ours`, because a matcher with no location filter reports in every
# header of the toolchain and abseil too: measured over this tree, 9 GB of
# query output against 41 MB and a style_checks_test that ran 12 minutes, not
# seconds (an `ours` of `anything()`). So the filter stays in the queries and
# is checked here.
OURS_FILTER = "(^|/)" + OURS.pattern[1:]
# The matcher of the Backing* layer ("door" in its name), which reads
# dcfs/backing_syscalls.{h,cc} only: a path filter of its own is its scope,
# not a tree of OURS skipped.
DOOR_LAYER_MATCHERS = frozenset({"door_twin_call"})
# A matcher with a location condition on the declaration its match refers to
# (the befriended class), not on the match itself: it still says `ours` for
# the match, and the condition is not a filter that skips trees.
DECLARATION_LOCATION_MATCHERS = frozenset({"friend_of_testonly"})
# A matcher whose rule is for test code alone, by russ's word (F4076): its path
# filter is that scope. It says `ours` as well.
TEST_CODE_MATCHERS = frozenset({"absent_value_default"})
# What narrows the files a matcher reports in. The pinned clang-query takes
# (checked by //tools:style_matchers_test, forms/forms.query): `m` and `l` for
# `match` and `let`; leading blanks; a `#` as a comment anywhere outside a
# string, to the end of the line, also inside a matcher; and a command that
# goes on over lines while its parentheses are open. A `.bind` alone on the
# next line is an error, which ends the script.
LOCATION_RE = re.compile(r"\bis(?:Expansion)?In(?:Main|System|File)\w*")
OURS_NAME = "ours"
MATCH_WORDS = ("m", "match")
LET_WORDS = ("l", "let")


def _tokens(line):
    """The tokens of a query command (comments already removed): `(`, `)`,
    names, and strings (kept whole, `\\"` an escape inside one); anything
    else is dropped."""
    out, i = [], 0
    while i < len(line):
        c = line[i]
        if c == '"':
            j = i + 1
            while j < len(line) and line[j] != '"':
                j += 2 if line[j] == "\\" else 1
            out.append(("str", line[i:j + 1]))
            i = j + 1
        elif c in "()":
            out.append((c, c))
            i += 1
        elif c.isalnum() or c == "_":
            j = i
            while j < len(line) and (line[j].isalnum() or line[j] == "_"):
                j += 1
            out.append(("name", line[i:j]))
            i = j
        else:
            i += 1
    return out


def _without_comment(line):
    """The line up to a `#` outside a string."""
    i = 0
    while i < len(line):
        if line[i] == '"':
            i += 1
            while i < len(line) and line[i] != '"':
                i += 2 if line[i] == "\\" else 1
        elif line[i] == "#":
            return line[:i]
        i += 1
    return line


def _commands(text):
    """[(word, rest)] of the commands of a query file: comments removed, and
    the lines of a command joined while its parentheses are open."""
    cmds, pending, depth = [], "", 0
    for line in text.splitlines():
        line = _without_comment(line)
        pending += " " + line
        depth = 0
        for kind, _ in _tokens(pending):
            depth += (kind == "(") - (kind == ")")
        if depth > 0:
            continue
        pending = pending.strip()
        if pending:
            word, _, rest = pending.partition(" ")
            cmds.append((word, rest))
        pending = ""
    if pending.strip():
        word, _, rest = pending.strip().partition(" ")
        cmds.append((word, rest))
    return cmds


def _effects(rest, lets):
    """What the matcher text `rest` does to the files a matcher reports in,
    as (includes, excludes): `includes` if a location filter (or a `let` that
    holds one) narrows to some files, `excludes` if one exempts some. Each
    `unless(` flips the sense of what it holds. `lets` is {name: (includes,
    excludes)}; `ours` is the one allowed inclusion."""
    includes = excludes = False
    stack = []  # for each open paren: does it close an unless?
    flips = 0
    previous = None
    for kind, token in _tokens(rest):
        if kind == "(":
            is_unless = previous == "unless"
            stack.append(is_unless)
            flips += is_unless
        elif kind == ")" and stack:
            flips -= stack.pop()
        elif kind == "name":
            effect = None
            if LOCATION_RE.fullmatch(token):
                effect = (True, False)
            elif token in lets and token != OURS_NAME:
                effect = lets[token]
            if effect:
                inc, exc = effect
                if flips % 2:
                    inc, exc = exc, inc
                includes |= inc
                excludes |= exc
        previous = token if kind == "name" else None
    return includes, excludes


FUNCTIONS_FILE = "00_functions"
BIND_RE = re.compile(r'\.bind\("(\w+)"\)')


def gen_config(tidy_text, queries, libc_names_text=""):
    """The configuration clang-tidy runs the matchers with (F4044): `tidy_text`
    (.clang-tidy) with `custom-*` enabled and a custom check per file of
    tools/style_matchers, `queries` {name: text}, each the file's own
    commands behind the `let`s of 00_functions.query (which the clang-query
    session of old gave every file). A file is a check named for its rule
    (`banned_std`: `banned-std`) with a diagnostic for the name it binds as
    that rule; 00_functions.query is the check `function`, one diagnostic
    for each of FUNCTION_RULE_KINDS. A command a custom check does not take
    (`set`), a file with no `match`, and a rule the file never binds are
    ValueErrors: a check with no matcher would report nothing.

    Each message is the name of its rule, so no two checks have one message:
    clang-tidy prints diagnostics of one place and one message as one, with
    the checks as aliases. The comment lines of .clang-tidy are left out: the
    configuration is an input of every style action, and a comment that
    changed would lint the whole tree again."""
    problems = []
    prelude = [("let", rest)
               for word, rest in _commands(queries[FUNCTIONS_FILE])
               if word in LET_WORDS]
    # The libc and syscall names whose result is a failure the caller must
    # handle (failure_dropped.query): the vocabulary of raw_syscall, read from
    # tools/raw_syscalls_names.txt so that no second list is kept by hand.
    libc_names = [line.strip() for line in libc_names_text.splitlines()
                  if line.strip() and not line.startswith("#")]
    if libc_names:
        prelude.append(("let", "failingLibc hasAnyName(%s)" % ", ".join(
            '"%s"' % name for name in libc_names)))
    checks = []
    for name in sorted(queries):
        where = "tools/style_matchers/%s.query" % name
        commands = [("let", rest) if word in LET_WORDS else ("match", rest)
                    for word, rest in _commands(queries[name])
                    if word in LET_WORDS + MATCH_WORDS]
        problems += ["%s: the command `%s` is not one a clang-tidy custom "
                     "check takes; fix: remove it" % (where, word)
                     for word, _ in _commands(queries[name])
                     if word not in LET_WORDS + MATCH_WORDS]
        if not [c for c in commands if c[0] == "match"]:
            problems.append("%s has no `match` command, so its check would "
                            "register no matcher" % where)
            continue
        own = [] if name == FUNCTIONS_FILE else prelude
        text = "\n".join("%s %s" % c for c in own + commands)
        bound = set(BIND_RE.findall(text))
        if name == FUNCTIONS_FILE:
            rule, wanted = FUNCTION_RULE, [k for k in FUNCTION_RULE_KINDS
                                           if k in bound]
        else:
            rule, wanted = name, [name] if name in bound else []
        if not wanted:
            bound_name = (FUNCTION_RULE_KINDS[0] if name == FUNCTIONS_FILE
                          else rule)
            problems.append("%s never binds the name %s, so its check would "
                            "report nothing; fix: end a match with "
                            '.bind("%s")' % (where, bound_name, bound_name))
            continue
        checks.append((rule.replace("_", "-"), text, wanted))
    if problems:
        raise ValueError("\n".join(problems))
    tidy_text = re.sub(r"^[ \t]*#[^\n]*\n", "", tidy_text, flags=re.MULTILINE)
    enabled = re.sub(r"(^Checks:[^\n]*\n(\s+)-\*,\n)", r"\1\2custom-*,\n",
                     tidy_text, count=1, flags=re.MULTILINE)
    if enabled == tidy_text:
        raise ValueError(".clang-tidy: Checks has no `-*,` line to follow")
    out = [enabled.rstrip("\n"), "", "CustomChecks:"]
    for name, text, wanted in checks:
        out += ["  - Name: %s" % name, "    Query: |"]
        out += ["      " + line for line in text.split("\n")]
        out.append("    Diagnostic:")
        for bind in wanted:
            out += ["      - BindName: %s" % bind,
                    '        Message: "%s"' % bind, "        Level: Warning"]
    return "\n".join(out) + "\n"


def path_filter_problems(query_texts):
    """Problems with the path filters of the matchers {name: text}. clang-query
    runs every file in one session, so a `let` of one file is seen by all
    that follow. (1) 00_functions.query has exactly one `let ours`, whose
    isExpansionInFileMatching is OURS_FILTER, and no other file redefines
    `ours`. (2) No command of a matcher file narrows the files it reports in
    (a location matcher, or a `let` that holds one, outside an even number of
    `unless(`) except through `ours`, and each says `ours`. Exemptions
    (`unless(isExpansionInFileMatching(...))`) are fine. The Backing*-layer
    matchers have a scope of their own, named in DOOR_LAYER_MATCHERS, and so
    has a rule for test code alone (TEST_CODE_MATCHERS)."""
    problems = []
    lets = {}
    names = sorted(query_texts, key=lambda n: (n != "00_functions", n))
    defined = []
    for name in names:
        where = "tools/style_matchers/%s.query" % name
        uses_ours = False
        for word, rest in _commands(query_texts[name]):
            if word in LET_WORDS:
                let_name, _, body = rest.strip().partition(" ")
                if let_name == OURS_NAME:
                    defined.append((name, body.strip()))
                    continue
                lets[let_name] = _effects(body, lets)
            elif word in MATCH_WORDS:
                includes, _ = _effects(rest, lets)
                if includes and name not in (DOOR_LAYER_MATCHERS |
                                             DECLARATION_LOCATION_MATCHERS |
                                             TEST_CODE_MATCHERS):
                    problems.append(
                        "%s: a path filter of its own narrows what the "
                        "matcher reports in: say `ours`, the trees of OURS"
                        % where)
                uses_ours |= any(k == "name" and t == OURS_NAME
                                 for k, t in _tokens(rest))
        if (name not in DOOR_LAYER_MATCHERS and name != "00_functions"
                and not uses_ours):
            problems.append("%s: says no `ours`, so it reports in every "
                            "header of the toolchain; fix: give its match "
                            "`ours`, as the other queries do; see "
                            "tools/style_matchers/00_functions.query" % where)
    want = 'isExpansionInFileMatching("%s")' % OURS_FILTER
    if defined != [("00_functions", want)]:
        problems.append(
            "tools/style_matchers/00_functions.query: needs exactly one "
            "command `let ours %s`, and no other file may define `ours`"
            % want)
    return problems


def matcher_file_problems(query_texts):
    """Every matcher file {name: text} is a known rule and begins with a
    comment that names the style section it enforces; every rule has a file;
    and each judges the trees of OURS (path_filter_problems)."""
    problems = path_filter_problems(query_texts)
    for name, text in sorted(query_texts.items()):
        if name == "00_functions":
            continue
        if name not in MATCHER_RULES:
            problems.append("tools/style_matchers/%s.query is not in "
                            "MATCHER_RULES; fix: add %s to MATCHER_RULES in "
                            "tools/style_checks.py, or delete the file"
                            % (name, name))
        header = text.split("\nmatch ", 1)[0].split("\nlet ", 1)[0]
        if "docs/style.md" not in header:
            problems.append("tools/style_matchers/%s.query: the leading "
                            "comment must name the docs/style.md section it "
                            "enforces" % name)
    problems += ["tools/style_matchers/%s.query is missing; fix: write the "
                 "query file, or remove %s from MATCHER_RULES in "
                 "tools/style_checks.py" % (rule, rule)
                 for rule in MATCHER_RULES if rule not in query_texts]
    return problems


# A matcher that asks for a type (hasType, returns, pointee, or the sugar-
# removing hasCanonicalType and hasUnqualifiedDesugaredType) reads the type as
# written unless it says otherwise: a `using` hides a table, a Status or an
# enum from hasType(hasDeclaration(...)), which sees the alias (F4032: four
# matchers missed that way).
TYPE_QUESTION_RE = re.compile(
    r"\b(?:hasType|returns|pointee|hasCanonicalType|"
    r"hasUnqualifiedDesugaredType)\(")
ALIAS_REASON_RE = re.compile(r"^#\s*alias:\s*\S", re.MULTILINE)
ALIAS_LINE_RE = re.compile(r"\busing\s+(\w+)\s*=")
# How far above a `// HIT` line the alias may be spelled (a signature, a
# declaration of the variable that has the alias type).
ALIAS_WINDOW = 10


def alias_fixture_problems(query_texts, sources):
    """A matcher file {name: text} that asks for a type (TYPE_QUESTION_RE in
    its commands, not its comments) has a known-bad fixture {path: text} with
    a `using NAME = ...;` alias that a `// HIT` line uses: the line itself or
    one of the ten before it names the alias. Or the query says in a comment
    `# alias: WHY` an alias cannot matter to it (banned_std reports the alias
    itself)."""
    problems = []
    for name, text in sorted(query_texts.items()):
        code = "\n".join(line for line in text.splitlines()
                         if not line.lstrip().startswith("#"))
        if (name == FUNCTIONS_FILE or not TYPE_QUESTION_RE.search(code) or
                ALIAS_REASON_RE.search(text)):
            continue
        path = "tools/style_matchers/%s_bad.cc" % name
        lines = sources.get(path, "").splitlines()
        aliases = {m.group(1) for line in lines
                   for m in [ALIAS_LINE_RE.search(line)] if m}
        pattern = (re.compile(r"\b(?:%s)\b" % "|".join(map(re.escape, aliases)))
                   if aliases else None)

        def near(number):
            """The line `number` and the ones before it, but not the line
            that makes an alias (only the marked line itself may)."""
            first = max(0, number - ALIAS_WINDOW)
            return " ".join(line for index, line in enumerate(lines[first:number],
                                                              first + 1)
                            if index == number or not ALIAS_LINE_RE.search(line))

        used = bool(pattern) and any(
            pattern.search(near(number))
            for number, line in enumerate(lines, 1) if HIT_RE.search(line))
        if not used:
            problems.append(
                "tools/style_matchers/%s.query asks for a type, and %s has no "
                "`// HIT` line that uses a `using` alias; fix: add to the "
                "fixture an alias of the type (`using Name = ...;`) and a "
                "marked line that goes through it, and make the query read "
                "the canonical type (hasCanonicalType) if it misses; or write "
                "`# alias: WHY` in the query where an alias cannot matter"
                % (name, path))
    return problems


THIN_CALL_RE = re.compile(r"\bsyscalls::(\w+)")


def door_called_names(findings):
    """The thin `dcfs::syscalls` names the Backing* functions call: those of the
    door_twin_call matcher's reports (the calls made inside a function of a
    named namespace other than dcfs::syscalls defined in
    backing_syscalls.{h,cc}, a Backing* function), read from the call's source
    line."""
    names = set()
    for f in findings:
        if f.rule == DOOR_CALL_RULE:
            match = THIN_CALL_RE.search(f.message)
            if match:
                names.add(match.group(1))
    return names


def twin_list_problems(query_text, called):
    """Problems with the names thin_syscall_twin.query lists against the thin
    functions the Backing* functions call (25.57): each is listed, and the list
    names no other. `called` is door_called_names of the compiler's findings,
    so a Backing* function is found whatever its declaration looks like."""
    listed = set(re.findall(r'"::dcfs::syscalls::(\w+)"', query_text))
    fix = ("; fix: make the list of \"::dcfs::syscalls::\" names in "
           "tools/style_matchers/thin_syscall_twin.query name exactly the thin "
           "functions the Backing* functions call; see "
           "docs/rules/style/backing-syscalls-only-in-backing.md")
    if not listed or not called:
        return ["thin_syscall_twin.query lists no thin function, or "
                "door_twin_call reports no call in backing_syscalls.{h,cc}"
                + fix]
    return (["thin_syscall_twin.query does not list syscalls::%s, which a "
             "Backing* function calls%s" % (n, fix)
             for n in sorted(called - listed)] +
            ["thin_syscall_twin.query lists syscalls::%s, which no Backing* "
             "function calls%s" % (n, fix) for n in sorted(listed - called)])


RAW_NAMES_LINE_RE = re.compile(r"^let rawLibc .*$", re.MULTILINE)


def raw_names_problems(query_text, names_text):
    """Problems with the names raw_syscall.query lists (its `let rawLibc`)
    against tools/raw_syscalls_names.txt, the vocabulary of the rule: each name
    of the file is in the query and the query names no other, and the file
    names none twice. The two lists are one list kept in two files, because a
    clang-query script cannot read a file."""
    line = RAW_NAMES_LINE_RE.search(query_text)
    listed = set(re.findall(r'"(\w+)"', line.group(0))) if line else set()
    names = [l.strip() for l in names_text.splitlines()
             if l.strip() and not l.startswith("#")]
    fix = ("; fix: make the `let rawLibc` list of "
           "tools/style_matchers/raw_syscall.query and "
           "tools/raw_syscalls_names.txt name the same functions, each once; "
           "see docs/rules/style/no-raw-syscalls.md")
    if not listed or not names:
        return ["raw_syscall.query has no `let rawLibc` list, or "
                "raw_syscalls_names.txt names nothing" + fix]
    return (["raw_syscalls_names.txt names %s twice%s" % (n, fix)
             for n in sorted({n for n in names if names.count(n) > 1})] +
            ["raw_syscall.query does not list %s, which "
             "raw_syscalls_names.txt names%s" % (n, fix)
             for n in sorted(set(names) - listed)] +
            ["raw_syscall.query lists %s, which raw_syscalls_names.txt "
             "does not name%s" % (n, fix)
             for n in sorted(listed - set(names))])


SUPPRESSION_RE = re.compile(r"\bNOLINT(?:NEXTLINE|BEGIN)?\b(?P<rest>[^\n]*)")
CHECKS_RE = re.compile(
    r"^\((?P<checks>[a-z][a-z0-9-]*(?:\.[a-z0-9-]+)*"
    r"(?:,\s*[a-z][a-z0-9-]*(?:\.[a-z0-9-]+)*)*)\)(?P<reason>.*)$")
COMMENT_NOISE_RE = re.compile(r"/\*|\*/|//|[\\:;,.\-]")
RAW_STRING_RE = re.compile(r'R"([^ ()\\\t\v\f\n]{0,16})\(')
MIN_REASON_WORDS = 3


def has_reason(text):
    """True if `text`, less comment punctuation, has MIN_REASON_WORDS words."""
    return len(COMMENT_NOISE_RE.sub(" ", text).split()) >= MIN_REASON_WORDS


def comments(text):
    """[(first line, comment text)] of the C++ `text`, in order.

    Skips string, raw string and character literals, so that a NOLINT inside
    one is not a comment, as in clang-tidy, which reads comments only."""
    found = []
    i, line, size = 0, 1, len(text)
    while i < size:
        two = text[i:i + 2]
        if two == "//":
            end = text.find("\n", i)
            end = size if end < 0 else end
            found.append((line, text[i:end]))
            i = end
        elif two == "/*":
            end = text.find("*/", i + 2)
            end = size if end < 0 else end + 2
            found.append((line, text[i:end]))
            line += text.count("\n", i, end)
            i = end
        elif text[i] == '"':
            raw = RAW_STRING_RE.match(text, i - 1) if i and text[i - 1] == "R" else None
            if raw:
                end = text.find(")" + raw.group(1) + '"', i)
                end = size if end < 0 else end + len(raw.group(1)) + 2
            else:
                end = i + 1
                while end < size and text[end] not in '"\n':
                    end += 2 if text[end] == "\\" else 1
                end += 1
            line += text.count("\n", i, end)
            i = end
        elif text[i] == "'" and not (i and text[i - 1].isalnum()):
            end = i + 1
            while end < size and text[end] not in "'\n":
                end += 2 if text[end] == "\\" else 1
            i = end + 1
        else:
            line += text[i] == "\n"
            i += 1
    return found


def suppression_problems(sources):
    """Problems with the NOLINT comments in {path: text}.

    Clang-tidy honours a NOLINT in any comment, so every comment that has one
    (also one that only mentions the word) must name its check or checks in
    parentheses (no wildcard) and give a reason: on the same line after the
    parenthesis, or in the comment on the line directly above."""
    problems = []
    for path, text in sorted(sources.items()):
        lines = text.splitlines()
        for first, comment in comments(text):
            for match in SUPPRESSION_RE.finditer(comment):
                number = first + comment.count("\n", 0, match.start())
                where = "%s:%d" % (path, number)
                checks = CHECKS_RE.match(match.group("rest").strip())
                if not checks:
                    problems.append(
                        "%s: NOLINT must name its check(s) in parentheses, "
                        "e.g. NOLINT(misc-no-recursion)" % where)
                    continue
                custom = [c.strip() for c in checks.group("checks").split(",")
                          if c.strip().startswith(CUSTOM_PREFIX)]
                if custom:
                    problems.append(
                        "%s: NOLINT(%s) silences a custom check, a matcher of "
                        "tools/style_matchers; the matchers have no "
                        "suppression: change the code so that the matcher "
                        "does not report it, or narrow its .query file"
                        % (where, ", ".join(custom)))
                    continue
                above = lines[number - 2].strip() if number > 1 else ""
                above_is_comment = above.startswith(("//", "/*")) or above.endswith("*/")
                above_is_suppression = bool(SUPPRESSION_RE.search(above))
                reason_above = (above_is_comment and not above_is_suppression and
                                has_reason(above))
                if not (has_reason(checks.group("reason")) or reason_above):
                    problems.append(
                        "%s: NOLINT needs a reason on the same line after the "
                        "check names, or in the comment directly above"
                        % where)
    return problems


def tidy_denials(text):
    """Problems with the deny-list of a .clang-tidy: every `-check` of Checks
    has a line `#   check: reason` above it."""
    match = re.search(r"^Checks:\s*(?:>-?\s*)?'?(.*?)'?\s*^\w", text,
                      re.MULTILINE | re.DOTALL)
    if not match:
        return [".clang-tidy has no Checks"]
    denied = re.findall(r"(?:^|[,\s])-([a-z][a-z0-9-]*)(?=[,\s]|$)",
                        match.group(1))
    problems = []
    customs = re.findall(r"(?:^|[,\s])-(custom-[^\s,]*)", match.group(1))
    problems += [".clang-tidy denies %s, a custom check: the matchers of "
                 "tools/style_matchers cannot be switched off there; fix: "
                 "take it out of Checks" % check for check in customs]
    for check in denied:
        if check in customs:
            continue
        if not re.search(r"^#\s+%s: \S" % re.escape(check), text, re.MULTILINE):
            problems.append(
                ".clang-tidy denies %s with no `#   %s: reason` line"
                % (check, check))
    return problems


def run_scoped(output_paths, scope, allowlist_text, tidy_config_text, sources,
               thin_allowlist_text, walk_allowlist_text="", macros_text=""):
    """Problems of the files in `scope` (a set of workspace paths) alone.

    The same checks as `run`, with the same allowlist and configuration, over
    the outputs for some translation units: what `run` says about those
    files, which is what tools/style_check.py promises. Left out, because a
    subset of the outputs cannot answer them: the stale allowances of
    tools/approved_macros.txt, and the allowlist lines of other files. A line
    of a header in the scope is never stale: repo-wide, its findings come from
    the translation units of every target that includes it, and these are
    only some of them. `sources` is {path: text}; only the scope's are read.
    The sites of thin_syscall_twin are compared with `thin_allowlist_text`,
    as `run` does, lines of files in the scope only; so are those of
    unordered_walk, with `walk_allowlist_text`. The macro-usage findings of
    the macros `macros_text` (tools/approved_macros.txt) gives an allowance
    are not findings, as in `run`."""
    findings, functions, failures = read_outputs(
        output_paths, allowed_macros(macros_text), sources)
    findings = sorted(set(findings + assert_findings(sources)))
    counts = keyed([f for f in findings if f.file in scope], functions)
    enforced, _ = split_report_only(counts)
    enforced, thin = split_thin_twin(enforced)
    enforced, walks = split_unordered_walk(enforced)
    allowed = {key: count
               for key, count in parse_allowlist(allowlist_text).items()
               if key[0] in scope}
    scoped = [f for f in findings if f.file in scope]
    complexity_allowed = {
        key: values
        for key, values in parse_complexities(allowlist_text).items()
        if key[0] in scope}
    thin_allowed = {
        key: count
        for key, count in parse_allowlist(thin_allowlist_text).items()
        if key[0] in scope}
    walk_allowed = {
        key: count
        for key, count in parse_allowlist(walk_allowlist_text).items()
        if key[0] in scope}
    return (failures + tidy_denials(tidy_config_text) +
            suppression_problems({path: text for path, text in sources.items()
                                  if path in scope}) +
            compare(enforced, allowed, stale_suffixes=(".cc",),
                    way_out=new_way_out) +
            complexity_problems(complexities(scoped, functions),
                                complexity_allowed,
                                stale_suffixes=(".cc",)) +
            compare(thin, thin_allowed, THIN_TWIN_ALLOWLIST, THIN_TWIN_FIX,
                    stale_suffixes=(".cc",)) +
            compare(walks, walk_allowed, UNORDERED_ALLOWLIST, UNORDERED_FIX,
                    stale_suffixes=(".cc",)))


def bazelrc_copts(bazelrc_text, config, option="copt"):
    """The `build:<config> --<option> X` lines of .bazelrc, in order."""
    prefix = "build:%s --%s " % (config, option)
    return [line[len(prefix):].strip()
            for line in bazelrc_text.splitlines()
            if line.startswith(prefix)]


def sanitizer_copt_problems(bzl_text, bazelrc_text):
    """style_checks.bzl's _SANITIZER_COPTS, which the shadows of a target
    that holds only in a sanitizer build compile with, must be the copt lines
    of .bazelrc's build:asan, build:ubsan and build:msan: a drift analyses with
    stale flags."""
    import ast
    table = None
    for node in ast.parse(bzl_text).body:
        if (isinstance(node, ast.Assign) and
                [t.id for t in node.targets if isinstance(t, ast.Name)] ==
                ["_SANITIZER_COPTS"]):
            table = ast.literal_eval(node.value)
    if table is None:
        return ["style_checks.bzl has no _SANITIZER_COPTS"]
    return ["style_checks.bzl's _SANITIZER_COPTS[%r] is %s, but .bazelrc's "
            "build:%s --copt lines are %s" %
            (config, table.get(config), config,
             bazelrc_copts(bazelrc_text, config))
            for config in ("asan", "ubsan", "msan")
            if table.get(config) != bazelrc_copts(bazelrc_text, config)]


def sanitized_transition_problems(bzl_text, bazelrc_text):
    """test/qemu/sanitized.bzl's SANITIZER_COPTS and SANITIZER_LINKOPTS,
    which its transition adds to the guest's dcfs, must be the --copt and
    --linkopt lines of .bazelrc's build:asan and build:ubsan: a drift builds
    the guest's dcfs without the sanitizer the test is there for. Any other
    line of those configs must be one the transition reproduces
    (--strip=never and the sanitizer flag), or it is named: the transition
    would silently leave it out (a --copt=X form, --features, --define,
    --per_file_copt, --host_copt, another --strip)."""
    import ast
    tables = {}
    for node in ast.parse(bzl_text).body:
        if isinstance(node, ast.Assign):
            for target in node.targets:
                if (isinstance(target, ast.Name) and
                        target.id.startswith("SANITIZER_")):
                    tables[target.id] = ast.literal_eval(node.value)
    problems = []
    for config in ("asan", "ubsan"):
        reproduced = ("--strip=never",
                      "--//tools/build_settings:sanitizer=%s" % config)
        prefix = "build:%s " % config
        for line in bazelrc_text.splitlines():
            if not line.startswith(prefix):
                continue
            flag = line[len(prefix):].strip()
            if (flag.startswith(("--copt ", "--linkopt ")) or
                    flag in reproduced):
                continue
            problems.append(
                "%s: sanitized.bzl does not reproduce this line (add it to "
                "the transition and to style_checks.py's list): %s" %
                (config, line.strip()))
    for name, option in (("SANITIZER_COPTS", "copt"),
                         ("SANITIZER_LINKOPTS", "linkopt")):
        if name not in tables:
            problems.append("sanitized.bzl has no %s; fix: define %s in "
                            "test/qemu/sanitized.bzl" % (name, name))
            continue
        for config in ("asan", "ubsan"):
            want = bazelrc_copts(bazelrc_text, config, option)
            if tables[name].get(config) != want:
                problems.append(
                    "sanitized.bzl's %s[%r] is %s, but .bazelrc's "
                    "build:%s --%s lines are %s; fix: make that list in "
                    "test/qemu/sanitized.bzl equal those lines, in order" %
                    (name, config, tables[name].get(config), config, option,
                     want))
    return problems


def analysed_files(output_paths):
    """The source files that have a clang-tidy output among `output_paths`
    (`<package>/_style/<target>/<file>.tidy.txt`)."""
    files = set()
    for path in output_paths:
        path = normalize(path)
        marker = "/_style/"
        if not path.endswith(".tidy.txt") or marker not in path:
            continue
        rest = path.split(marker, 1)[1]
        if "/" in rest:
            target, name = rest.split("/", 1)
            files.add(name[:-len(".tidy.txt")])
            files.add("*" + target)
    return files


def unanalysed_problems(expected_text, output_paths):
    """A problem for each C++ target with a source file that no output covers
    (25.21): a target the aspect never saw is a gap in the check, however it
    came about. `expected_text` has a line `//pkg:target path` per file that
    style_findings_here wants analysed (a .cc file, or the headers of a
    target with no .cc file; `*` for a target with a generated source, any
    output of the target); a target built from the same sources as an
    analysed one is covered by that one's outputs."""
    have = analysed_files(output_paths)
    missing = {}
    for line in expected_text.splitlines():
        if not line.strip():
            continue
        label, _, path = line.partition(" ")
        if path == "*":
            path = "*" + label.rpartition(":")[2]
        if path not in have:
            missing.setdefault(label, []).append(path)
    return ["%s is not analysed by the style checks "
            "(no clang-tidy output for %s): the aspect made no output for "
            "the target; look at _shadow and _build_of in "
            "tools/style_checks.bzl (a target built only in a sanitizer "
            "configuration is analysed through them), and at its "
            "target_compatible_with; "
            "see docs/rules/style/structural-style-checks.md"
            % (label, ", ".join(sorted(paths)))
            for label, paths in sorted(missing.items())]


def run(output_paths, allowlist_text, tidy_config_text, sources, macros_text,
        thin_allowlist_text, twin_query_text=None, expected_text="",
        raw_query_text=None, raw_names_text=None, walk_allowlist_text=""):
    """(problems, report lines). `sources` is {path: text} of our C++;
    `macros_text` is tools/approved_macros.txt (25.64): its allowances drop
    the macro-usage findings of their macros, and one that no output reports
    is stale;
    `thin_allowlist_text` is tools/thin_syscall_twin_sites.txt (25.57);
    `walk_allowlist_text` is tools/unordered_walk_sites.txt (F3003);
    `twin_query_text`, if given, is thin_syscall_twin.query, whose list of
    names is checked against the Backing* functions' calls;
    `expected_text` lists
    the files every C++ target needs analysed (unanalysed_problems);
    `raw_query_text` and `raw_names_text`, if given, are raw_syscall.query and
    tools/raw_syscalls_names.txt, whose names must agree
    (raw_names_problems)."""
    reported = set()
    for path in output_paths:
        if path.endswith(".tidy.txt"):
            with open(path, encoding="utf-8", errors="replace") as f:
                reported |= macro_names(f.read())
    findings, functions, failures = read_outputs(
        output_paths, allowed_macros(macros_text), sources)
    findings = sorted(set(findings + assert_findings(sources)))
    counts = keyed(findings, functions)
    enforced, report = split_report_only(counts)
    enforced, thin = split_thin_twin(enforced)
    enforced, walks = split_unordered_walk(enforced)
    problems = (failures + tidy_denials(tidy_config_text) +
                suppression_problems(sources) +
                compare(enforced, parse_allowlist(allowlist_text),
                        way_out=new_way_out) +
                complexity_problems(complexities(findings, functions),
                                    parse_complexities(allowlist_text)) +
                compare(thin, parse_allowlist(thin_allowlist_text),
                        THIN_TWIN_ALLOWLIST, THIN_TWIN_FIX) +
                compare(walks, parse_allowlist(walk_allowlist_text),
                        UNORDERED_ALLOWLIST, UNORDERED_FIX) +
                unordered_walk_problems(walk_allowlist_text))
    problems += unanalysed_problems(expected_text, output_paths)
    if twin_query_text is not None:
        problems += twin_list_problems(twin_query_text,
                                       door_called_names(findings))
    if raw_query_text is not None:
        problems += raw_names_problems(raw_query_text, raw_names_text or "")
    problems += approved_macros.stale_allowances(
        approved_macros.parse(macros_text), reported)
    per_rule = collections.Counter()
    for key, count in counts.items():
        per_rule[key[2]] += count
    for values in complexities(findings, functions).values():
        per_rule[COMPLEXITY_RULE] += len(values)
    lines = ["%6d %s%s" % (count, rule,
                           " (report only)" if rule in REPORT_ONLY else "")
             for rule, count in sorted(per_rule.items())]
    lines += ["report-only: " + format_line(k, v)
              for k, v in sorted(report.items())]
    return problems, lines


def unsanitized_transition_problems(bzl_text, bazelrc_text):
    """test/qemu/unsanitized.bzl's _MSAN_COPTS and _MSAN_LINKOPTS, which its
    transition strips from a third-party guest helper under --config=msan,
    must be the --copt and --linkopt lines of .bazelrc's build:msan: a flag
    added to the config and not to the transition would leave the helper
    instrumented, in a process that MemorySanitizer reports false positives
    for. Any other line of build:msan must be one the transition reproduces
    (--strip=never, --custom_malloc=..., the sanitizer flag), or it is named."""
    import ast
    tables = {}
    for node in ast.parse(bzl_text).body:
        if isinstance(node, ast.Assign):
            for target in node.targets:
                if (isinstance(target, ast.Name) and
                        target.id in ("_MSAN_COPTS", "_MSAN_LINKOPTS")):
                    tables[target.id] = ast.literal_eval(node.value)
    problems = []
    for line in bazelrc_text.splitlines():
        m = re.match(r"(\w+):msan\s+(.*)$", line.strip())
        if not m:
            continue
        command, flag = m.group(1), m.group(2).strip()
        if command != "build":
            # A copt, a linkopt or a custom_malloc of test:msan or
            # common:msan reaches the helpers' transition as well, and the
            # transition strips only build:msan's.
            if re.match(r"--(copt|linkopt|custom_malloc)\b", flag):
                problems.append(
                    "msan: only build:msan may set copts, linkopts or "
                    "custom_malloc (unsanitized.bzl strips those lists); "
                    "fix: move this line to build:msan and the transition: "
                    "%s" % line.strip())
            continue
        if (flag.startswith(("--copt ", "--linkopt ", "--custom_malloc=")) or
                flag in ("--strip=never", "--//tools/build_settings:sanitizer=msan")):
            continue
        problems.append(
            "msan: unsanitized.bzl does not reproduce this line (add it to "
            "the transition and to style_checks.py's list): %s" % line.strip())
    for name, option in (("_MSAN_COPTS", "copt"),
                         ("_MSAN_LINKOPTS", "linkopt")):
        if name not in tables:
            problems.append("unsanitized.bzl has no %s; fix: define %s in "
                            "test/qemu/unsanitized.bzl" % (name, name))
            continue
        want = bazelrc_copts(bazelrc_text, "msan", option)
        if tables[name] != want:
            problems.append(
                "unsanitized.bzl's %s is %s, but .bazelrc's build:msan "
                "--%s lines are %s; fix: make that list in "
                "test/qemu/unsanitized.bzl equal those lines, in order" %
                (name, tables[name], option, want))
    return problems


def gen_config_main(argv):
    """`style_check.py gen-config OUT TIDY QUERY...`: writes the configuration
    (gen_config) of .clang-tidy file TIDY and the matcher files QUERY to OUT:
    the build action of //tools/style_matchers:tidy_config. 0, or 1 with the
    refusal printed."""
    if len(argv) < 3:
        print("usage: style_check.py gen-config OUT TIDY QUERY... "
              "raw_syscalls_names.txt")
        return 2
    with open(argv[1], encoding="utf-8") as f:
        tidy = f.read()
    queries = {}
    libc_names = ""
    for path in argv[2:]:
        with open(path, encoding="utf-8") as f:
            if path.endswith("raw_syscalls_names.txt"):
                libc_names = f.read()
            else:
                queries[os.path.basename(path)[:-len(".query")]] = f.read()
    try:
        text = gen_config(tidy, queries, libc_names)
    except ValueError as e:
        print(e)
        return 1
    with open(argv[0], "w", encoding="utf-8") as f:
        f.write(text)
    return 0
