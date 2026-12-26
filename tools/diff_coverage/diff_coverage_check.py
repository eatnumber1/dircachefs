# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Fails when a changed line or branch has no hit (step 25.39a).

  diff_coverage_check.py --lcov L --diff D --exemptions docs/coverage.md
      [--prefix P]...

This is the two-input form (a report and a diff, as files); the command
people run is diff_coverage_run.py, which finds both itself.

AGENTS.md: new code arrives fully covered. The coverage gate compares only
the total with the baseline, so a new uncovered branch passes while the total
stays above it. This check reads Bazel's combined lcov (`bazel coverage`:
DA and BRDA records, as tools/coverage_gate.cc reads it) and the changed
lines of a commit range (`git diff -U0 FIRST^ LAST`), and names every added
or touched line with no hit, and every branch of such a line that was never
taken, unless docs/coverage.md lists it with a reason.

A line with no DA record is not executable (a comment, a declaration) and is
not checked. Only .cc, .h and .c files under a --prefix (default dcfs/,
bench/ and tools/) are checked; the .c files are the guest helpers
(tools/base/testutil.c, waitexit.c, fhtest.c), instrumented as dcfs is and
exported with the guest's profiles (F4022). Not judged: tools/kernel_bugs/
(see KERNEL_BUGS). A changed non-test .cc or .c (under dcfs/, bench/ or
tools/) that has no record in the report at all (no instrumented binary
links it, so none of its lines ran) is named as a whole.

The command people run, diff_coverage_run.py, also drops the added lines that
change no behaviour (a dropped qualifier of a namespace the range retires, a
reflow, a comment: tools/unchanged_lines.h), which //tools:unchanged_lines
lists; the history gate chooses its files by the same list. They are no
changed lines: nothing is checked on them, and a file left with none is not
named (drop_unchanged).

The listing is the table under the heading `## Exempt changed lines` of the
exemptions file: one row per exemption, `| File | Text of the line | Reason
|`. A changed line is listed when the row's file is the changed file and the
row's text is a substring of the line. A file with no record is listed by the
text `(no coverage record)`, or by rows that match every one of its changed
lines; one under tools/parser_proof/proof_only/ needs no row. In a cell,
`\\|` is a pipe and a pair of backticks around the text is dropped.

Prints one line per finding and a summary; exits 0 when there is none, 1 when
there is, 2 when an input cannot be read.
"""

import argparse
import re
import sys

import coverage_diff

DEFAULT_PREFIXES = ("bedrock/", "dcfs/", "fusewire/", "bench/", "tools/")
CODE_SUFFIXES = (".cc", ".h", ".c")
# The reproducers of kernel bugs (casefold_helper.c, handle_helper.c) are
# run by hand against a kernel, or by manual guest tests that expect the
# kernel to fail, and are in no coverage object: they carry no records, so
# they are out of scope (docs/coverage.md, "Scope"; F4022).
KERNEL_BUGS = "tools/kernel_bugs/"
NO_RECORD = "(no coverage record)"
# What only proofs use (the harnesses and stubs crux-llvm runs on bitcode) is
# in this directory, and no program runs it: with no record it needs no row.
# A record of it is judged as any file's, so a source that a test takes in
# later loses the exemption by itself.
PROOF_ONLY = "tools/parser_proof/proof_only/"
PROOF_ONLY_REASON = ("a source only proofs run (%s): no program runs it" %
                     PROOF_ONLY)
SECTION = "Exempt changed lines"

HUNK = re.compile(r"^@@ -\d+(?:,(\d+))? \+(\d+)(?:,(\d+))? @@")
SEPARATOR_CELL = re.compile(r"^:?-+:?$")


def changed_lines(diff_text):
    """Returns {file: [(line number, text)]} of the added lines of a diff.

    The lines of the new side of every hunk that the diff adds or modifies; a
    deletion adds none. Reads `git diff -U0` and, by the hunks' counts, also
    a diff with context.
    """
    changed = {}
    name = None
    old_left = new_left = new_no = 0
    for raw in diff_text.splitlines():
        if old_left > 0 or new_left > 0:
            if raw.startswith("+") and new_left > 0:
                if name is not None:
                    changed.setdefault(name, []).append((new_no, raw[1:]))
                new_no += 1
                new_left -= 1
            elif raw.startswith("-") and old_left > 0:
                old_left -= 1
            elif raw.startswith(" ") and old_left > 0 and new_left > 0:
                old_left -= 1
                new_left -= 1
                new_no += 1
            continue
        if raw.startswith("+++ "):
            name = new_name(raw[4:])
            continue
        hunk = HUNK.match(raw)
        if hunk:
            old_left = 1 if hunk.group(1) is None else int(hunk.group(1))
            new_no = int(hunk.group(2))
            new_left = 1 if hunk.group(3) is None else int(hunk.group(3))
    return changed


def drop_unchanged(changed, text):
    """`changed` without the lines that `text`, the output of
    //tools:unchanged_lines, lists as `unchanged LINE NAME` rows.

    A file left with no changed line is dropped. Raises ValueError, naming the
    row, when an `unchanged` row is no such row; other rows are not read.
    """
    unchanged = set()
    for row in text.splitlines():
        if not row.startswith("unchanged "):
            continue
        _, number, name = (row.split(" ", 2) + ["", ""])[:3]
        if not name or not number.isdigit():
            raise ValueError("bad row of the unchanged lines: %r" % row)
        unchanged.add((name, int(number)))
    kept = {}
    for name, lines in changed.items():
        rest = [line for line in lines if (name, line[0]) not in unchanged]
        if rest:
            kept[name] = rest
    return kept


def new_name(field):
    """The path of a `+++ ` header: None for /dev/null, else without `b/`."""
    field = field.split("\t")[0]
    if field == "/dev/null":
        return None
    if field.startswith('"'):
        raise ValueError("quoted file name in the diff (run git with "
                         "-c core.quotepath=off and no odd characters): " +
                         field)
    return field[2:] if field.startswith("b/") else field


def cells(row):
    """The cells of a Markdown table row; `\\|` is a pipe inside a cell."""
    row = row.strip()
    if not row.endswith("|") or row.endswith("\\|"):
        raise ValueError("a table row must end with |")
    parts = re.split(r"(?<!\\)\|", row[1:-1])
    result = []
    for part in parts:
        part = part.strip()
        if len(part) >= 2 and part.startswith("`") and part.endswith("`"):
            part = part[1:-1]
        result.append(part.replace("\\|", "|"))
    return result


def is_separator(line):
    try:
        return line.startswith("|") and all(
            SEPARATOR_CELL.match(c) for c in cells(line))
    except ValueError:
        return False


def load_exemptions(text):
    """Returns [(file, text of the line, reason)] of the exemption table.

    Raises ValueError, naming the line, when the section is missing or a row
    lacks a file, a text or a reason.
    """
    lines = text.splitlines()
    start = None
    for i, line in enumerate(lines):
        if line.strip() == "## " + SECTION:
            start = i
            break
    if start is None:
        raise ValueError('no "## %s" section' % SECTION)
    exemptions = []
    for i in range(start + 1, len(lines)):
        line = lines[i]
        if line.startswith("#"):
            break
        if not line.startswith("|"):
            continue
        try:
            row = cells(line)
        except ValueError as e:
            raise ValueError("line %d: %s" % (i + 1, e)) from None
        if is_separator(line):
            continue
        if i + 1 < len(lines) and is_separator(lines[i + 1]):
            continue  # the header row
        if len(row) != 3 or not all(row):
            raise ValueError("line %d: a row needs a file, the text of the "
                             "line and a reason" % (i + 1))
        exemptions.append(tuple(row))
    return exemptions


def is_test_source(name):
    """A test source or a test-only helper: what coverage measures is the
    code under test, so these are never judged (as coverage_gate.cc)."""
    return name.endswith("_test.cc") or "/testonly/" in name


def checked(name, prefixes):
    return (name.startswith(prefixes) and name.endswith(CODE_SUFFIXES)
            and not name.startswith(KERNEL_BUGS)
            and not is_test_source(name))


def record_required(name):
    """Whether a changed file that the report has no record of is a finding:
    a non-test .cc or .c, wherever it is checked. A report with no record of it
    means no instrumented binary links it, so none of its lines ran. That
    holds under tools/ and bench/ too: a change there with no test used to
    pass (docs/plan/notes/F277c-diff-coverage-cost-2026-10-30.md, "The
    fail-open case").
    A header has its lines in the records of the objects that include it."""
    return name.endswith((".cc", ".c")) and not is_test_source(name)


def branch_order(key):
    return tuple(int(x) if x.isdigit() else -1 for x in key[2:]) + key[2:]


def findings(changed, coverage, prefixes=DEFAULT_PREFIXES):
    """Returns ([(file, line or None, what, text)], changed lines checked).

    `what` is "line has no hit", "branch B.N was never taken" or "no
    coverage record"; `text` is the line's text, or NO_RECORD.
    """
    found = []
    checked_lines = 0
    for name in sorted(changed):
        if not checked(name, prefixes):
            continue
        record = coverage.get(name)
        if record is None:
            if record_required(name):
                found.append((name, None, "no coverage record", NO_RECORD))
            continue
        for number, text in changed[name]:
            checked_lines += 1
            if record.get(("line", number)) == 0:
                found.append((name, number, "line has no hit", text))
            branches = sorted((k for k in record
                               if k[0] == "branch" and k[1] == number),
                              key=branch_order)
            for key in branches:
                if record[key] == 0:
                    found.append((name, number, "branch %s.%s was never taken"
                                  % (key[2], key[3]), text))
    return found, checked_lines


def row_reason(name, text, exemptions):
    """The reason of the first row of file `name` whose text is in `text`."""
    return next((r for f, t, r in exemptions if f == name and t in text),
                None)


def lines_reason(name, lines, exemptions):
    """The joined reasons of rows matching all of a file's changed lines.

    For a file with no record: None when a changed line matches no row. A
    reason that several rows share is given once.
    """
    reasons = [row_reason(name, text, exemptions) for _, text in lines]
    if None in reasons:
        return None
    return "; ".join(dict.fromkeys(reasons))


def split_listed(found, exemptions, changed):
    """Returns (unlisted findings, {(file, line): reason} of the listed).

    A file with no record is listed by the row text NO_RECORD, or by rows
    that match every one of its changed lines (as a line row lists a line of
    a file that has a record); one unmatched line leaves it unlisted.
    """
    unlisted = []
    listed = {}
    for item in found:
        name, number, _, text = item
        reason = row_reason(name, text, exemptions)
        if reason is None and number is None:
            if name.startswith(PROOF_ONLY):
                reason = PROOF_ONLY_REASON
            else:
                reason = lines_reason(name, changed[name], exemptions)
        if reason is None:
            unlisted.append(item)
        else:
            listed[(name, number)] = reason
    return unlisted, listed


def where(name, number):
    return name if number is None else "%s:%d" % (name, number)


def read(path):
    with open(path, "r", errors="replace") as f:
        return f.read()


def parsed_text(text, parse, name):
    """Returns parse(text); raises ValueError naming what the text is."""
    try:
        return parse(text)
    except ValueError as e:
        raise ValueError("%s: %s" % (name, e)) from None


def parsed(path, parse):
    """Returns parse(the text of path); raises ValueError naming the path."""
    try:
        text = read(path)
    except OSError as e:
        raise ValueError("%s: %s" % (path, e.strerror or e)) from None
    return parsed_text(text, parse, path)


def main(argv, out=sys.stdout):
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--lcov", required=True)
    parser.add_argument("--diff", required=True)
    parser.add_argument("--exemptions", required=True)
    parser.add_argument("--prefix", action="append", default=[],
                        help="check files under this path (repeatable)")
    try:
        args = parser.parse_args(argv)
    except SystemExit as e:
        return 2 if e.code else 0
    prefixes = tuple(args.prefix) or DEFAULT_PREFIXES

    try:
        coverage = parsed(args.lcov, coverage_diff.parse)
        changed = parsed(args.diff, changed_lines)
        exemptions = parsed(args.exemptions, load_exemptions)
    except ValueError as e:
        print("diff_coverage: %s" % e, file=out)
        return 2

    return verdict(coverage, changed, exemptions, prefixes, out)


def verdict(coverage, changed, exemptions, prefixes, out):
    """Prints the findings and the summary; returns 0 when nothing is
    uncovered and 1 when something is."""
    found, checked_lines = findings(changed, coverage, prefixes)
    unlisted, listed = split_listed(found, exemptions, changed)
    for (name, number), reason in sorted(
            listed.items(), key=lambda kv: (kv[0][0], kv[0][1] or 0)):
        print("%s: listed in docs/coverage.md: %s" % (where(name, number),
                                                      reason), file=out)
    for name, number, what, text in unlisted:
        print("%s: %s: %s" % (where(name, number), what, text), file=out)
    if not unlisted:
        print("diff_coverage: ok: %d changed lines checked, none uncovered" %
              checked_lines, file=out)
        return 0
    lines = sum(1 for f in unlisted if f[2] == "line has no hit")
    files = sum(1 for f in unlisted if f[1] is None)
    print("diff_coverage: FAIL: %d uncovered (lines %d, branches %d, files "
          "%d) among %d changed lines; cover them, or list each in "
          "docs/coverage.md under \"%s\" with its reason" %
          (len(unlisted), lines, len(unlisted) - lines - files, files,
           checked_lines, SECTION), file=out)
    return 1
