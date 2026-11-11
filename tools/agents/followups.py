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
import signal
import subprocess
import sys

COLUMNS = ("id", "date", "owner", "trigger", "what", "status")
FOLLOWUPS_PATH = ("docs", "plan", "followups.tsv")
# One file per row, named by its id: F12 is docs/plan/followups/F12.tsv and
# holds that row's one line (russ, 2026-11-11: "The followups.tsv is a major
# problem. It keeps causing issues. Break it up into multiple files right
# now."). Two branches that add rows add different files, so no merge driver
# and no ledger comparison is needed, and a stale copy of one row cannot
# delete another. OLD_FILE is the single file the rows were in until F853.
FOLLOWUPS_DIR = ("docs", "plan", "followups")
FOLLOWUPS_DIR_PATH = "/".join(FOLLOWUPS_DIR)
OLD_FILE = "/".join(FOLLOWUPS_PATH)
ORCHESTRATOR = "orchestrator"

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
SUBJECT_STEP_RE = re.compile(r"[^\s:]+")
STATUS_WORD_RE = re.compile(r"[A-Za-z]+")
# How much of a row's `what` the wake message and the dashboard's terminal
# view quote, ellipsis included: the 80-column line width the repository keeps
# (docs/rules/style/markdown-style.md, docs/rules/style/python-style.md), so a
# quoted `what` fits a line of the width the repository's own text is held to.
WHAT_CHARS = 80
# The git arguments that list main's log, each commit's time (%ct) beside
# its subject: the subjects fired() reads (subjects_of parses them back
# out), and the moment a merged: trigger fired -- the commit that landed
# the step, which the dashboard's not-dispatched flag counts from (russ,
# 2026-10-24: the flag counts from the firing, not the row's date).
MAIN_FIRE_ARGS = ("log", "main", "--format=%ct %s")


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


def ids_at(run_git, rev):
    """(row ids in number order, whether `rev` has OLD_FILE) at `rev`. The
    ids are the files' F<n> of FOLLOWUPS_DIR_PATH/F<n>.tsv and, at a
    revision from before the split, OLD_FILE's rows. Any other path under
    the directory (a stray file, a nested F9.tsv) counts by its whole path,
    so land refuses it as a new row and parse_files names it. `run_git(*args)`
    returns git's stdout and raises when git fails, so a revision git does
    not know raises rather than reading as no rows."""
    # --full-tree: "Do not limit the listing to the current working
    # directory. Implies --full-name." (git-ls-tree(1)); without it the
    # pathspecs are relative to the caller's directory and list nothing.
    listed = run_git("ls-tree", "-r", "-z", "--full-tree", "--name-only",
                     rev, "--", FOLLOWUPS_DIR_PATH + "/", OLD_FILE)
    paths = [path for path in listed.split("\0") if path]
    prefix = FOLLOWUPS_DIR_PATH + "/"
    ids = [id_of(path[len(prefix):]) or path for path in paths
           if path != OLD_FILE]
    single = OLD_FILE in paths
    if single:
        text = run_git("show", "%s:%s" % (rev, OLD_FILE))
        ids += [line.split("\t", 1)[0]
                for line in text.split("\n")[1:] if line]
    # F<digits> with no leading zero: by length, then text, is number order.
    return sorted(ids, key=lambda i: (len(i), i)), single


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
        found = text.split("\t", 1)[0]
        if found != row_id:
            problems.append("%s: holds the row %s: a file is named by its "
                            "row's id" % (name, found))
            continue
        numbered.append((int(row_id[1:]), name, text))
    numbered.sort()
    names = [name for _, name, _ in numbered]
    rows, found = parse("\t".join(COLUMNS) + "\n"
                        + "".join(text for _, _, text in numbered))
    # parse numbers the header line 1, so the row of names[i] is line i + 2;
    # the header is built here, so no problem names line 1.
    problems += [LINE_RE.sub(lambda m: names[int(m.group(1)) - 2], p, 1)
                 for p in found]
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


def subjects_of(log_lines):
    """The subject of each line of MAIN_FIRE_ARGS's output.

    Each line is the commit's time (%ct), one space, the subject (%s);
    fired reads only the subjects.
    """
    return [line.partition(" ")[2] for line in log_lines]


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


def shorten(text, width=WHAT_CHARS):
    """text on one line, cut to width columns, "..." included, if longer."""
    text = one_line(text)
    return text if len(text) <= width else text[:width - 3].rstrip() + "..."


def wake_message(rows):
    quoted = []
    for row in rows:
        quoted.append("%s [%s] %s" % (row["id"], one_line(row["trigger"]),
                                      shorten(row["what"])))
    return ("follow-ups fired for the orchestrator: %s; see "
            "docs/plan/followups.tsv or run python3 -I "
            "tools/agents/followups.py fired" % "; ".join(quoted))


def read_attempted(path):
    """The ids already attempted; none if the state file does not exist."""
    try:
        with open(path, encoding="utf-8") as f:
            state = json.load(f)
    except FileNotFoundError:
        return []
    attempted = state.get("attempted") if isinstance(state, dict) else None
    if not isinstance(attempted, list) or not all(
            isinstance(i, str) for i in attempted):
        raise ValueError('want {"attempted": [ids]}')
    return attempted


def write_attempted(path, attempted):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    temporary = path + ".tmp"
    with open(temporary, "w", encoding="utf-8") as f:
        json.dump({"attempted": attempted}, f)
        f.write("\n")
    os.replace(temporary, path)


def wake_new(fired_rows, state_path, script, run):
    """Wakes the orchestrator once for fired rows it was not yet told of.

    run(argv) returns (exit status, output) and may raise OSError or
    subprocess.SubprocessError (a timeout). Only the rows owned by the
    orchestrator count. Their ids go into state_path before the script runs,
    so a row is attempted once, whether the script succeeds or not: a failure
    is returned as the error text, once, and the rows are never offered again
    (to wake for one again, delete its id from the file). If the ids cannot be
    recorded, nothing is woken, since the next refresh could not tell. No
    script, no wake. Returns None, or the error text.
    """
    rows = [r for r in fired_rows if r["owner"] == ORCHESTRATOR]
    if not rows or not script:
        return None
    try:
        attempted = read_attempted(state_path)
    except (OSError, ValueError) as e:
        return "cannot read %s, so no wake: %s" % (state_path, e)
    new = [r for r in rows if r["id"] not in attempted]
    if not new:
        return None
    ids = ", ".join(r["id"] for r in new)
    try:
        write_attempted(state_path, attempted + [r["id"] for r in new])
    except OSError as e:
        return "cannot write %s, so no wake for %s: %s" % (state_path, ids, e)
    try:
        status, output = run([script, wake_message(new)])
    except (OSError, subprocess.SubprocessError) as e:
        return "cannot run %s for %s: %s" % (script, ids, e)
    if status != 0:
        return "%s exited %d for %s: %s" % (
            script, status, ids, one_line(output))
    return None


def run_in_own_group(argv, timeout):
    """Runs argv in a session of its own; returns (status, output).

    On a timeout the whole process group is killed, not only the child, so
    nothing the script started (a headless claude, say) outlives the call,
    and subprocess.TimeoutExpired is raised. Output is stdout and stderr.
    """
    with subprocess.Popen(argv, stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT, text=True,
                          start_new_session=True) as proc:
        try:
            output, _ = proc.communicate(timeout=timeout)
        except subprocess.TimeoutExpired:
            with contextlib.suppress(ProcessLookupError):
                os.killpg(proc.pid, signal.SIGKILL)
            # The group held the pipe: this returns when all of it is dead.
            proc.communicate()
            raise
    return proc.returncode, output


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
        argv = ["git", "-C", repo, *MAIN_FIRE_ARGS]
        try:
            status, output = run(argv)
        except OSError as e:
            status, output = 127, str(e)
        if status != 0:
            stderr.write("followups: %s exited %d: %s\n"
                         % (" ".join(argv), status, one_line(output)))
            return 1
        subjects = subjects_of(output.splitlines())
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
