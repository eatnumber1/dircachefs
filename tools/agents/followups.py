# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The reader of the follow-up rows of docs/plan/followups/.

One file per row (F12.tsv for F12) holds that row's one line. read_dir reads
the directory, parse_files turns the files into rows and the defects of the
set, and is_open says whether a row is open. tools/repo_shape.py is the user:
one_copy_of_each_library asks for open rows. //tools/repo_shape:followup_rows
reads the rows for the checks that are C++, followup_defects among them.

A trigger is one of three forms, each optionally followed by a parenthesised
note, or free text:

    merged:STEP        a commit on main whose subject starts with STEP
    closed:ID          the row ID is done
    date:YYYY-MM-DD    that day has come

A row is open when its status is empty or starts with the word `open`. An open
row has one owner, of OWNERS; a closed one keeps the owner it had.
"""

import datetime
import os
import re

COLUMNS = ("id", "date", "owner", "trigger", "what", "status")
# Who can own an open row: a session of docs/plan/followups/README.md, or russ
# (row F4086: 184 open rows named foremen who were gone).
OWNERS = ("Integration", "Product", "Mechanization", "russ")
# One file per row, named by its id: F12 is docs/plan/followups/F12.tsv and
# holds that row's one line (russ, 2026-11-11: "The followups.tsv is a major
# problem. It keeps causing issues. Break it up into multiple files right
# now."). Two branches that add rows add different files, so no merge driver
# and no ledger comparison is needed, and a stale copy of one row cannot
# delete another.
FOLLOWUPS_DIR = ("docs", "plan", "followups")
FOLLOWUPS_DIR_PATH = "/".join(FOLLOWUPS_DIR)

ID_RE = re.compile(r"F\d+$")
FILE_RE = re.compile(r"(F\d+)\.tsv$")
LINE_RE = re.compile(r"\bline (\d+)")
# A form, then optionally a note in parentheses; anything else after the
# value is a malformed trigger, not free text.
FORM_RE = re.compile(r"(merged|closed|date):(\S*)(?:\s+\(.*\))?$")
FORM_PREFIX_RE = re.compile(r"(merged|closed|date):")
VALUE_RES = {
    "merged": re.compile(r"\d+(?:\.\d+)?[0-9A-Za-z-]*$"),
    "closed": ID_RE,
    "date": re.compile(r"\d{4}-\d{2}-\d{2}$"),
}
STATUS_WORD_RE = re.compile(r"[A-Za-z]+")


def parse_trigger(text):
    """Returns (kind, value): kind is merged, closed or date, or text.

    Raises ValueError for a trigger that starts like a form but is not one.
    """
    if not FORM_PREFIX_RE.match(text):
        return "text", text
    match = FORM_RE.match(text)
    if match is None:
        raise ValueError(
            "trigger %r is not %s:VALUE with an optional (note)"
            % (text, text.split(":", 1)[0]))
    kind, value = match.groups()
    if not VALUE_RES[kind].match(value):
        raise ValueError("trigger %r: %r is not a valid %s value"
                         % (text, value, kind))
    if kind == "date":
        try:
            datetime.date.fromisoformat(value)
        except ValueError:
            raise ValueError("trigger %r: %r is not a day" % (text, value))
    return kind, value


def parse(text):
    """Returns (rows, problems): a dict per row, and a line per defect.

    The defects are the file's shape: the header, six fields per row, unique
    ids, a real date, an owner, and a trigger that is a form of this module or
    free text. A row with a defect is still returned if it has six fields.
    """
    lines = text.split("\n")
    if lines[-1] == "":
        lines.pop()
    if not lines or lines[0].split("\t") != list(COLUMNS):
        return [], ["line 1: the header must be %s" % "\t".join(COLUMNS)]
    numbered, problems, seen = [], [], {}
    for number, line in enumerate(lines[1:], 2):
        if not line.strip():
            problems.append("line %d is empty" % number)
            continue
        fields = line.split("\t")
        if len(fields) != len(COLUMNS):
            problems.append("line %d: %d fields, want %d"
                            % (number, len(fields), len(COLUMNS)))
            continue
        row = dict(zip(COLUMNS, fields))
        numbered.append((number, row))
        problems += row_problems(number, row, seen)
    problems += [
        "line %d: trigger %r names no row" % (number, row["trigger"])
        for number, row in numbered
        if closed_target(row) not in (None, *seen)]
    return [row for _, row in numbered], problems


def id_of(name):
    """The row id of a followups file name (F12 for F12.tsv), or None for a
    name that is not F<number>.tsv."""
    match = FILE_RE.match(name)
    return match.group(1) if match else None


def read_dir(path):
    """{file name: text} of the directory `path`, or None if it is missing.
    An entry that is no regular UTF-8 file has the text None, which
    parse_files reports."""
    if not os.path.isdir(path):
        return None
    files = {}
    for name in os.listdir(path):
        full = os.path.join(path, name)
        files[name] = None
        if os.path.isfile(full):
            try:
                with open(full, encoding="utf-8") as f:
                    files[name] = f.read()
            except UnicodeDecodeError:
                pass
    return files


def parse_files(files):
    """(rows, problems) of the followups files {name: text}, as parse reads
    the single file: rows in the order of their numbers, and each problem
    named by its file."""
    problems, numbered = [], []
    for name in sorted(files):
        row_id, text = id_of(name), files[name]
        if row_id is None or text is None:
            problems.append("%s: not a row file: a row is a regular UTF-8 "
                            "file named F<number>.tsv" % name)
            continue
        if text.count("\n") != 1 or not text.endswith("\n"):
            problems.append("%s: a row file holds one line ending in a "
                            "newline" % name)
            continue
        held = text.split("\t", 1)[0]
        if held != row_id:
            problems.append("%s: holds the row %s: a file is named by its "
                            "row's id" % (name, held))
            continue
        numbered.append((int(row_id[1:]), name, text))
    numbered.sort()
    names = [name for _, name, _ in numbered]
    rows, parsed_problems = parse(
        "\t".join(COLUMNS) + "\n"
        + "".join(text for _, _, text in numbered))
    # parse numbers the header line 1, so the row of names[i] is line i + 2;
    # the header is built here, so no problem names line 1.
    problems += [LINE_RE.sub(lambda m: names[int(m.group(1)) - 2], p, 1)
                 for p in parsed_problems]
    return rows, problems


def row_problems(number, row, seen):
    """The defects of one row; records its id in seen (id -> line)."""
    found = []
    if not ID_RE.match(row["id"]):
        found.append("line %d: id %r is not F and a number"
                     % (number, row["id"]))
    elif row["id"] in seen:
        found.append("line %d: id %s is already used on line %d"
                     % (number, row["id"], seen[row["id"]]))
    else:
        seen[row["id"]] = number
    try:
        datetime.date.fromisoformat(row["date"])
    except ValueError:
        found.append("line %d: date %r is not YYYY-MM-DD"
                     % (number, row["date"]))
    if not row["owner"]:
        found.append("line %d: the owner is empty" % number)
    elif is_open(row) and row["owner"] not in OWNERS:
        found.append("line %d: owner %r of an open row is not one of %s"
                     % (number, row["owner"], ", ".join(OWNERS)))
    try:
        parse_trigger(row["trigger"])
    except ValueError as e:
        found.append("line %d: %s" % (number, e))
    return found


def closed_target(row):
    """The id a closed: trigger names, else None (also for a bad trigger)."""
    try:
        kind, value = parse_trigger(row["trigger"])
    except ValueError:
        return None
    return value if kind == "closed" else None


def status_word(row):
    match = STATUS_WORD_RE.match(row["status"].strip())
    return match.group().lower() if match else ""


def is_open(row):
    return status_word(row) in ("", "open")
