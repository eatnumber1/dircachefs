#!/usr/bin/env python3
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Which follow-ups of docs/plan/followups/ have fired.

Usage: followups.py fired [--repo DIR]
       followups.py migrate [--repo DIR] [--resolved ID]...
                            [--renumber OLD=NEW]...

`fired` lists, one per line and tab-separated (id, owner, trigger, what),
the open rows of DIR/docs/plan/followups/ (one file per row, F12.tsv for
F12) whose trigger has fired. DIR defaults to the repository this file is
in. Exit status 1 and a message on stderr if the directory is missing, a
file is malformed or git cannot list main.

`migrate` moves a branch from before the split (F853) onto it: run in the
lane where `git rebase origin/main` stopped on docs/plan/followups.tsv, it
writes the rows the stopped commit adds or changes as files, resolves the
single file as deleted and stages both, so `git rebase --continue` goes on.
A row the commit drops is kept and named on stderr: land refuses a lost row.
Where main changed a row the commit changes too, or holds another row under
an id the commit adds, writing would lose main's: migrate writes the other
rows, leaves the file unresolved and prints both lines and what to do. The
operator then states the resolution on a rerun: `--resolved ID` takes row
ID's staged file as it stands (merged by hand, or main's as it is), and
`--renumber ID=NEW` moves the commit's row to a new number for the rest of
the rebase (kept in the merge backend's rebase-merge/, so not under
`git rebase --apply`); a later commit's own row under NEW is refused until
it is renumbered too.

A trigger is one of three forms, each optionally followed by a parenthesised
note, or free text, which never fires:

    merged:STEP        a commit on main whose subject starts with STEP
                       (the subject's first word, up to a colon or a space)
    closed:ID          the row ID is done
    date:YYYY-MM-DD    that day has come

A row is open when its status is empty or starts with the word `open`, and
done when it starts with `done`. See tools/agents/README.md, "followups".

The dashboard refresh uses `read_dir`, `parse_files`, `fired` and
`wake_new`; `wake_new` runs the wake script once for the fired rows owned
by the orchestrator that did not wake it before. Nothing here polls,
retries or leaves a process running.
"""

import argparse
import contextlib
import datetime
import enum
import json
import os
import re
import signal
import subprocess
import sys
import typing

COLUMNS = ("id", "date", "owner", "trigger", "what", "status")
# One file per row, named by its id: F12 is docs/plan/followups/F12.tsv and
# holds that row's one line (russ, 2026-11-11: "The followups.tsv is a major
# problem. It keeps causing issues. Break it up into multiple files right
# now."). Two branches that add rows add different files, so no merge driver
# and no ledger comparison is needed, and a stale copy of one row cannot
# delete another. OLD_FILE is the single file the rows were in until F853.
FOLLOWUPS_DIR = ("docs", "plan", "followups")
FOLLOWUPS_DIR_PATH = "/".join(FOLLOWUPS_DIR)
OLD_FILE = "docs/plan/followups.tsv"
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


def row_file(row_id):
    """The repository path of row `row_id`: F12's is
    docs/plan/followups/F12.tsv."""
    return "%s/%s.tsv" % (FOLLOWUPS_DIR_PATH, row_id)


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


def number_order(row_id):
    """The sort key of row ids in number order: an F<digits> id has no
    leading zero, so by length and then text is by number."""
    return len(row_id), row_id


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
    prefix = FOLLOWUPS_DIR_PATH + "/"
    listed = run_git("ls-tree", "-r", "-z", "--full-tree", "--name-only",
                     rev, "--", prefix, OLD_FILE)
    paths = [path for path in listed.split("\0") if path]
    ids = [id_of(path[len(prefix):]) or path for path in paths
           if path != OLD_FILE]
    single = OLD_FILE in paths
    if single:
        text = run_git("show", "%s:%s" % (rev, OLD_FILE))
        ids += [line.split("\t", 1)[0]
                for line in text.split("\n")[1:] if line]
    return sorted(ids, key=number_order), single


class RegisterStatus(enum.Enum):
    """Why the issued-number register could not be read."""

    MISSING = enum.auto()
    UNREADABLE = enum.auto()


class RegisterProblem(typing.NamedTuple):
    """A register status and the original read error, if any."""

    status: RegisterStatus
    error: OSError | ValueError | None = None


def unissued_ids(old, new, register, read_numbers, seeded):
    """Returns (added rows, unissued rows, register problem or None).

    read_numbers() reads the register's issued numbers; seeded are numbers
    issued before that register existed. No new rows needs no register.
    The problem is None when no register is needed or it was read successfully;
    otherwise it is RegisterProblem(RegisterStatus.MISSING, None) when the
    path does not exist, or RegisterProblem(RegisterStatus.UNREADABLE, error)
    holding the original OSError or ValueError raised by read_numbers().
    Compare spellings, so F012 is not F12
    (dashboard_lanes_test.py:FNumberRowsTest).
    """
    added = [row for row in new if row not in old]
    if not added:
        return added, [], None
    if not os.path.exists(register):
        return added, [], RegisterProblem(RegisterStatus.MISSING)
    try:
        issued = {"F%d" % n for n in read_numbers()}
    except (OSError, ValueError) as error:
        return added, [], RegisterProblem(RegisterStatus.UNREADABLE, error)
    issued |= {"F%d" % n for n in seeded}
    return added, [row for row in added if row not in issued], None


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
    """The open rows whose trigger has fired, in the order of `rows`.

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
            "docs/plan/followups/ or run python3 -I "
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
    path = os.path.join(repo, *FOLLOWUPS_DIR)
    try:
        files = read_dir(path)
    except OSError as e:
        stderr.write("followups: cannot read %s: %s\n" % (path, e))
        return 1
    if files is None:
        stderr.write("followups: cannot read %s: no such directory\n" % path)
        return 1
    rows, problems = parse_files(files)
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


def stage_rows(run_git, stage):
    """{id: line} of OLD_FILE at index stage `stage` of a stopped merge
    (git-show(1): ":<n>:<path>" names the blob at stage n), or None when
    the stage holds no such file."""
    try:
        text = run_git("show", ":%d:%s" % (stage, OLD_FILE))
    except subprocess.CalledProcessError:
        return None
    return {line.split("\t", 1)[0]: line
            for line in text.split("\n")[1:] if line}


def head_row(run_git, row_id):
    """The text of row `row_id`'s file at HEAD (main's side of a stopped
    rebase), or None when HEAD has no such file. A git failure raises: it
    is no answer, never "main has no such row"."""
    if not run_git("ls-tree", "--name-only", "HEAD", "--",
                   row_file(row_id)).strip():
        return None
    return run_git("show", "HEAD:" + row_file(row_id))


# Where migrate keeps the renumbers stated so far (`--renumber OLD=NEW`), so
# a later stop of the same rebase sends OLD's changes to NEW: a file in the
# rebase's own state directory, which git removes when the rebase ends.
RENUMBER_STATE = "rebase-merge/followups-renumber"


def renumbered(rows, renumbers):
    """({id: line} with each renumbered row under its new id, the ids two
    rows would share): a renumber must stay one-to-one at every stop, or
    one row would overwrite another."""
    out, shared = {}, []
    for row_id, line in rows.items():
        new = renumbers.get(row_id, row_id)
        if new in out:
            shared.append(new)
        out[new] = new + line[len(row_id):]
    return out, shared


def migrate_command(repo, stdout, stderr, resolved=(), renumber=()):
    """Resolves a rebase stopped on OLD_FILE, deleted by main's split (F853)
    and changed by the commit being applied: stage 1 is the file the commit
    started from and stage 3 the commit's own (gitrevisions(7), git-merge(1)
    "HOW CONFLICTS ARE PRESENTED"; in a rebase the commit being replayed is
    "theirs"). Each row stage 3 adds or changes becomes its file; a row that
    clashes with main's is left to the operator, who states the resolution
    (`resolved`, `renumber`; migrate_rows), and the single file stays
    unresolved until none is left."""
    try:
        top = subprocess.run(["git", "-C", repo, "rev-parse",
                              "--show-toplevel"], capture_output=True,
                             text=True, check=True).stdout.strip()
    except (OSError, subprocess.CalledProcessError) as e:
        stderr.write("followups: migrate: %s is no git checkout: %s\n"
                     % (repo, e))
        return 1

    def run_git(*args):
        return subprocess.run(["git", "-C", top, *args], capture_output=True,
                              text=True, check=True).stdout

    base, theirs = stage_rows(run_git, 1), stage_rows(run_git, 3)
    if base is None or theirs is None:
        stderr.write("followups: migrate: nothing stopped on %s: run it where "
                     "`git rebase origin/main` stopped with that file deleted "
                     "by main and changed by the branch\n" % OLD_FILE)
        return 1
    try:
        state = os.path.join(top, run_git(
            "rev-parse", "--git-path", RENUMBER_STATE).strip())
        renumbers, refusal = stated_renumbers(
            run_git, state, renumber, set(base) | set(theirs))
        (base_rows, shared), (theirs_rows, more) = (
            renumbered(base, renumbers), renumbered(theirs, renumbers))
        if refusal is None and shared + more:
            refusal = ("%s would hold two of the branch's rows, a renumber's "
                       "and one of this commit: renumber the other too "
                       "(`--renumber %s=F<n>`)" % (
                           ", ".join(sorted(set(shared + more),
                                            key=number_order)),
                           sorted(set(shared + more), key=number_order)[0]))
        if refusal is None:
            written, clashes, refusal = migrate_rows(
                run_git, top, base_rows, theirs_rows, set(resolved))
        if refusal is not None:
            stderr.write("followups: migrate: nothing written: %s\n"
                         % refusal)
            return 1
        if renumber:
            with open(state, "w", encoding="utf-8") as f:
                json.dump(renumbers, f)
        if not clashes:
            run_git("rm", "-q", "--", OLD_FILE)
    except (OSError, ValueError, subprocess.CalledProcessError) as e:
        why = (getattr(e, "stderr", "") or str(e)).strip()
        stderr.write("followups: migrate: %s; the rows written so far are "
                     "staged, %s is not resolved\n" % (why, OLD_FILE))
        return 1
    if clashes:
        stderr.write("followups: migrate: wrote %s; %s is not resolved:\n%s"
                     % (", ".join(written) or "no row", OLD_FILE,
                        "".join("- %s\n" % c for c in clashes)))
        return 1
    dropped = sorted(set(base) - set(theirs), key=number_order)
    if dropped:
        stderr.write("followups: migrate: the commit drops %s; kept, since "
                     "land refuses a lost row: close a row with its status "
                     "instead\n" % ", ".join(dropped))
    stdout.write("followups: migrate: wrote %s; %s resolved as deleted; run "
                 "`git rebase --continue`\n"
                 % (", ".join(written) or "no row", OLD_FILE))
    return 0


def stated_renumbers(run_git, state, renumber, commit_ids):
    """(the renumber map: the one kept in `state` with `renumber`'s OLD=NEW
    pairs added, a refusal or None). NEW must be free: no row of main, of
    the commit (`commit_ids`, either stage) or of another renumber, or one
    row would overwrite another. A new pair needs `state`'s directory, the
    merge backend's rebase-merge/, to be kept for the rebase's later stops.
    """
    renumbers = {}
    if os.path.isfile(state):
        with open(state, encoding="utf-8") as f:
            renumbers = json.load(f)
    if renumber and not os.path.isdir(os.path.dirname(state)):
        return renumbers, ("no rebase-merge/ to keep --renumber for the "
                           "rebase's later stops: rebase with the merge "
                           "backend (no --apply)")
    for pair in renumber:
        old, _, new = pair.partition("=")
        if not (ID_RE.match(old) and ID_RE.match(new)):
            return renumbers, "--renumber %s is not OLD=NEW, two F<n> ids" % (
                pair)
        if renumbers.get(old) == new:
            continue
        taken = (new in commit_ids or new in renumbers
                 or new in renumbers.values())
        if taken or head_row(run_git, new) is not None:
            return renumbers, ("%s is taken (a row of main, of the commit or "
                               "of another renumber): take a number from "
                               "`python3 -I tools/agents/dashboard_lanes.py "
                               "f-number allocate TEXT`" % new)
        renumbers[old] = new
    return renumbers, None


def migrate_rows(run_git, top, base, theirs, resolved):
    """Writes and stages each row the commit adds or changes, except where
    main's file of it (HEAD) is neither the commit's starting line nor its
    new one: main changed the row too, or holds another row under the id.
    Such a clash ends only by the operator's word: `--resolved ID` takes the
    row's staged file as it stands (merged by hand, or main's as it is), and
    `--renumber ID=NEW` moves the commit's row to a new number. Nothing is
    written when `resolved` names a row that does not clash. Returns (the
    ids written, the clashes left, each with what to do, a refusal or
    None)."""
    rerun = "python3 -I tools/agents/followups.py migrate"
    writes, clashes, used = [], [], set()
    for row_id in sorted(theirs, key=number_order):
        line = theirs[row_id] + "\n"
        if base.get(row_id, "") + "\n" == line:
            continue
        held = head_row(run_git, row_id)
        if held == line:
            continue
        if held is None or (row_id in base and held == base[row_id] + "\n"):
            writes.append(row_id)
        elif row_id in resolved:
            used.add(row_id)
        elif row_id in base:
            clashes.append(
                "%s was changed by main too: main has `%s`, the commit has "
                "`%s`: stage %s holding both changes (or main's as it is), "
                "then `%s --resolved %s`" % (
                    row_id, held.rstrip("\n"), line.rstrip("\n"),
                    row_file(row_id), rerun, row_id))
        else:
            clashes.append(
                "%s is another row on main (`%s`): the commit's `%s` needs a "
                "new number: take one with `python3 -I tools/agents/"
                "dashboard_lanes.py f-number allocate TEXT`, then `%s "
                "--renumber %s=F<n>`" % (
                    row_id, held.rstrip("\n"), line.rstrip("\n"), rerun,
                    row_id))
    unknown = sorted(resolved - used, key=number_order)
    if unknown:
        # A row named that does not clash would be skipped, not written.
        return [], [], ("--resolved %s: no clash at this stop" %
                        ", ".join(unknown))
    for row_id in writes:
        with open(os.path.join(top, *row_file(row_id).split("/")), "w",
                  encoding="utf-8") as f:
            f.write(theirs[row_id] + "\n")
        run_git("add", "--", row_file(row_id))
    return writes, clashes, None


def main(argv, stdout=sys.stdout, stderr=sys.stderr, today=None,
         run=run_process):
    parser = argparse.ArgumentParser(
        prog="followups.py", description=__doc__.splitlines()[0])
    commands = parser.add_subparsers(dest="command", required=True)
    fired_parser = commands.add_parser(
        "fired", help="list the open rows whose trigger has fired")
    fired_parser.add_argument(
        "--repo", default=default_repo(),
        help="the repository whose docs/plan/followups/ and main to read")
    migrate_parser = commands.add_parser(
        "migrate", help="move a stopped rebase's rows of the single "
        "followups.tsv into files (F853)")
    migrate_parser.add_argument(
        "--repo", default=os.getcwd(),
        help="the lane where the rebase stopped (default: here)")
    migrate_parser.add_argument(
        "--resolved", action="append", default=[], metavar="ID",
        help="take row ID's staged file as the resolution of its clash")
    migrate_parser.add_argument(
        "--renumber", action="append", default=[], metavar="OLD=NEW",
        help="move the commit's row OLD, which clashes with main's, to NEW "
        "for the rest of the rebase")
    try:
        with contextlib.redirect_stderr(stderr):
            args = parser.parse_args(argv)
    except SystemExit as e:
        return e.code
    if args.command == "migrate":
        return migrate_command(args.repo, stdout, stderr, args.resolved,
                               args.renumber)
    return fired_command(args.repo, stdout, stderr,
                         today or datetime.date.today(), run)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
