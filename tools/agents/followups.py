#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Which follow-ups of docs/plan/followups.tsv have fired.

Usage: followups.py fired [--repo DIR]

Lists, one per line and tab-separated (id, owner, trigger, what), the open
rows of DIR/docs/plan/followups.tsv whose trigger has fired. DIR defaults to
the repository this file is in. Exit status 1 and a message on stderr if the
file is missing or malformed or git cannot list main.

A trigger is one of three forms, each optionally followed by a parenthesised
note, or free text, which never fires:

    merged:STEP        a commit on main whose subject starts with STEP
                       (the subject's first word, up to a colon or a space)
    closed:ID          the row ID is done
    date:YYYY-MM-DD    that day has come

A row is open when its status is empty or starts with the word `open`, and
done when it starts with `done`. See tools/agents/README.md, "followups".

The dashboard refresh uses `parse`, `fired` and `wake_new`; `wake_new` runs
the wake script once for the fired rows owned by the orchestrator that did
not wake it before. Nothing here polls, retries or leaves a process running.
"""

import argparse
import contextlib
import datetime
import json
import os
import re
import subprocess
import sys

COLUMNS = ("id", "date", "owner", "trigger", "what", "status")
FOLLOWUPS_PATH = ("docs", "plan", "followups.tsv")
ORCHESTRATOR = "orchestrator"

ID_RE = re.compile(r"F\d+$")
# A form, then optionally a note in parentheses; anything else after the
# value is a malformed trigger, not free text.
FORM_RE = re.compile(r"(merged|closed|date):(\S*)(?:\s+\(.*\))?$")
FORM_PREFIX_RE = re.compile(r"(merged|closed|date):")
VALUE_RES = {
    "merged": re.compile(r"\d+(?:\.\d+)?[0-9A-Za-z-]*$"),
    "closed": ID_RE,
    "date": re.compile(r"\d{4}-\d{2}-\d{2}$"),
}
SUBJECT_STEP_RE = re.compile(r"[^\s:]+")
STATUS_WORD_RE = re.compile(r"[A-Za-z]+")
# What of a row the wake message quotes: the longest `what` in the file is
# over 600 characters (2026-10-24), and the message is one line the
# orchestrator reads before it opens the file, so each row gets a short
# lead. Chosen, not measured.
MESSAGE_WHAT_CHARS = 80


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


def is_done(row):
    return status_word(row) == "done"


def wants_subjects(rows):
    """Whether fired needs the subjects of main: an open row waits on one.

    rows come from a parse that found no problem.
    """
    return any(is_open(row) and parse_trigger(row["trigger"])[0] == "merged"
               for row in rows)


def step_of_subject(subject):
    match = SUBJECT_STEP_RE.match(subject)
    return match.group() if match else ""


def fired(rows, subjects, today):
    """The open rows whose trigger has fired, in file order.

    rows come from a parse that found no problem, so every trigger is
    well-formed and every closed: names a row. subjects are the commit
    subjects of main; today is a datetime.date.
    """
    by_id = {row["id"]: row for row in rows}
    steps = {step_of_subject(s) for s in subjects}
    found = []
    for row in rows:
        if not is_open(row):
            continue
        kind, value = parse_trigger(row["trigger"])
        if kind == "merged":
            hit = value in steps
        elif kind == "closed":
            hit = is_done(by_id[value])
        elif kind == "date":
            hit = today >= datetime.date.fromisoformat(value)
        else:
            hit = False
        if hit:
            found.append(row)
    return found


def one_line(text):
    return " ".join(text.split())


def wake_message(rows):
    quoted = []
    for row in rows:
        what = one_line(row["what"])
        if len(what) > MESSAGE_WHAT_CHARS:
            what = what[:MESSAGE_WHAT_CHARS].rstrip() + "..."
        quoted.append("%s [%s] %s" % (row["id"], one_line(row["trigger"]),
                                      what))
    return ("follow-ups fired for the orchestrator: %s; see "
            "docs/plan/followups.tsv or run python3 -I "
            "tools/agents/followups.py fired" % "; ".join(quoted))


def read_woken(path):
    """The ids already woken for; none if the state file does not exist."""
    try:
        with open(path, encoding="utf-8") as f:
            state = json.load(f)
    except FileNotFoundError:
        return []
    woken = state.get("woken") if isinstance(state, dict) else None
    if not isinstance(woken, list) or not all(
            isinstance(i, str) for i in woken):
        raise ValueError('want {"woken": [ids]}')
    return woken


def write_woken(path, woken):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    temporary = path + ".tmp"
    with open(temporary, "w", encoding="utf-8") as f:
        json.dump({"woken": woken}, f)
        f.write("\n")
    os.replace(temporary, path)


def wake_new(fired_rows, state_path, script, run):
    """Wakes the orchestrator once for fired rows it was not woken for.

    run(argv) returns (exit status, output) and may raise OSError. Only the
    rows owned by the orchestrator count. The ids go into state_path after the
    script succeeded, so a row wakes once; a wake that failed is returned as
    the error text and records nothing: the next refresh offers the same rows
    again. No script, no wake. Returns None, or the error text.
    """
    rows = [r for r in fired_rows if r["owner"] == ORCHESTRATOR]
    if not rows or not script:
        return None
    try:
        woken = read_woken(state_path)
    except (OSError, ValueError) as e:
        return "cannot read %s, so no wake: %s" % (state_path, e)
    new = [r for r in rows if r["id"] not in woken]
    if not new:
        return None
    ids = ", ".join(r["id"] for r in new)
    try:
        status, output = run([script, wake_message(new)])
    except OSError as e:
        return "cannot run %s for %s: %s" % (script, ids, e)
    if status != 0:
        return "%s exited %d for %s: %s" % (
            script, status, ids, one_line(output))
    try:
        write_woken(state_path, woken + [r["id"] for r in new])
    except OSError as e:
        return ("woke the orchestrator for %s but cannot write %s, so they "
                "may wake it again: %s" % (ids, state_path, e))
    return None


def run_process(argv):
    done = subprocess.run(argv, stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT, text=True, check=False)
    return done.returncode, done.stdout


def default_repo():
    return os.path.dirname(os.path.dirname(os.path.dirname(
        os.path.realpath(__file__))))


def fired_command(repo, stdout, stderr, today, run):
    path = os.path.join(repo, *FOLLOWUPS_PATH)
    try:
        with open(path, encoding="utf-8") as f:
            rows, problems = parse(f.read())
    except OSError as e:
        stderr.write("followups: cannot read %s: %s\n" % (path, e))
        return 1
    if problems:
        for problem in problems:
            stderr.write("followups: %s: %s\n" % (path, problem))
        return 1
    subjects = []
    if wants_subjects(rows):
        argv = ["git", "-C", repo, "log", "main", "--format=%s"]
        try:
            status, output = run(argv)
        except OSError as e:
            status, output = 127, str(e)
        if status != 0:
            stderr.write("followups: %s exited %d: %s\n"
                         % (" ".join(argv), status, one_line(output)))
            return 1
        subjects = output.splitlines()
    for row in fired(rows, subjects, today):
        stdout.write("\t".join(one_line(row[c]) for c in (
            "id", "owner", "trigger", "what")) + "\n")
    return 0


def main(argv, stdout=sys.stdout, stderr=sys.stderr, today=None,
         run=run_process):
    parser = argparse.ArgumentParser(
        prog="followups.py", description=__doc__.splitlines()[0])
    commands = parser.add_subparsers(dest="command", required=True)
    fired_parser = commands.add_parser(
        "fired", help="list the open rows whose trigger has fired")
    fired_parser.add_argument(
        "--repo", default=default_repo(),
        help="the repository whose docs/plan/followups.tsv and main to read")
    try:
        with contextlib.redirect_stderr(stderr):
            args = parser.parse_args(argv)
    except SystemExit as e:
        return e.code
    return fired_command(args.repo, stdout, stderr,
                         today or datetime.date.today(), run)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
