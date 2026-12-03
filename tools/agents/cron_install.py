#!/usr/bin/env python3
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Install tools/agents/cron.tsv into the user's crontab (cold-boot slice 5).

Usage: cron_install.py [--dry-run | --check] [--table PATH] [--repo DIR]
                       [--home DIR] [--crontab PROGRAM] [--backup-dir DIR]

The table has one row per job, tab-separated: NAME, a five-field SCHEDULE,
COMMAND (run from the repository root, so it names tools/... paths) and LOG
(a file name under ~/.cache/dcfs, to which stdout and stderr are appended).
Blank lines and lines starting with # are ignored.

Each job becomes one crontab line ending in the marker `# dcfs-cron: NAME`.
(Cron has no trailing comments; the shell that runs the line treats the
marker as one.) The installer owns the lines that end in the marker and no
others: it replaces each where it stands, drops those whose NAME left the
table, appends the new rows, and keeps every other line as it is. Before it
replaces a crontab that has content, it saves the old one under
~/.cache/dcfs and prints the path. It refuses to write a crontab that
changed since it read it. As a best-effort guard against a job running
twice, it also refuses when an unmarked line already runs a table command;
remove that line by hand once.

The repository defaults to $BUILD_WORKSPACE_DIRECTORY, else the checkout this
file is in; a lane is not accepted as a default, pass --repo for it.

--dry-run prints the crontab it would write; --check exits 1 when the
installed crontab differs from the table. Neither writes anything.
"""

import argparse
import datetime
import os
import re
import shlex
import subprocess
import sys

MARKER = "# dcfs-cron:"
MANAGED = re.compile(r"  " + re.escape(MARKER) + r" (\S+)$")
NO_CRONTAB = re.compile(r"^no crontab for ")
PATH_DIRS = (".local/bin", ".npm-packages/bin")
PATH_SYSTEM = "/usr/local/bin:/usr/bin:/bin"
DEFAULT_TABLE = os.path.join(
    os.path.dirname(os.path.abspath(__file__)), "cron.tsv")
# A crontab can hold a mail address and the arguments of private jobs.
BACKUP_MODE = 0o600
FIELDS = 4
SCHEDULE_FIELDS = 5


# The scripts that queue or deliver a coordinator's turn. A cron row that
# runs one wakes a coordinator whether or not anything happened (russ,
# 2026-11-14: "if it's a timer (banned!) then it may be wasting tokens doing
# 'nothing'"), so the table refuses it, as it does a row naming a
# coordinator's session file.
COORDINATOR_WAKERS = ("foreman_session.py", "tell.py", "wake_orchestrator.py",
                      "wake-orchestrator.sh")
# Subcommands that queue a coordinator's turn though their script does not:
# sweep-deferred starts a foreman_session.py unit per coordinator state.
COORDINATOR_WAKER_SUBCOMMANDS = (("dashboard_lanes.py", "sweep-deferred"),)


class TableError(Exception):
    """The table is malformed; the message names the line."""


class Row:
    """One job of the table."""

    def __init__(self, name, schedule, command, log):
        self.name = name
        self.schedule = schedule
        self.command = command
        self.log = log

    def identity(self):
        """What an unmarked line must not contain to be a different job: the
        script and its first argument, a bare word or a file's basename."""
        words = shlex.split(self.command)
        script = next(w for w in words if w.endswith(".py"))
        key = [script]
        following = words[words.index(script) + 1:][:1]
        if following and following[0].isalpha():
            key.append(following[0])
        elif following and "." in os.path.basename(following[0]):
            key.append(os.path.basename(following[0]))
        return key


def parse_table(text):
    """The rows of a table text; raises TableError naming the line."""
    rows = []
    names = set()
    for number, line in enumerate(text.splitlines(), 1):
        stripped = line.strip()
        if not stripped or stripped.startswith("#"):
            continue
        fields = line.split("\t")
        where = f"table:{number}:"
        if len(fields) != FIELDS:
            raise TableError(
                f"{where} {FIELDS} fields wanted, got {len(fields)}")
        name, schedule, command, log = fields
        if not name or any(c.isspace() for c in name):
            raise TableError(f"{where} name {name!r} is empty or has space")
        if len(schedule.split()) != SCHEDULE_FIELDS:
            raise TableError(f"{where} schedule {schedule!r} is not "
                             f"{SCHEDULE_FIELDS} fields")
        if not log or "/" in log:
            raise TableError(f"{where} log {log!r} must be a file name")
        if name in names:
            raise TableError(f"{where} duplicate name {name}")
        row = Row(name, schedule, command, log)
        try:
            row.identity()
        except (ValueError, StopIteration):
            raise TableError(f"{where} command {command!r} must be a shell "
                             "word list that runs a .py script") from None
        words = shlex.split(command)
        if any(word.endswith(COORDINATOR_WAKERS)
               or word.endswith(".session.json")
               for word in words) or any(
                   word.endswith(script) and following == subcommand
                   for script, subcommand in COORDINATOR_WAKER_SUBCOMMANDS
                   for word, following in zip(words, words[1:])):
            raise TableError(
                f"{where} command {command!r} wakes a coordinator on a "
                "schedule; a coordinator wakes on an event, never a timer "
                "(F957)")
        if "\\%" in command:
            raise TableError(f"{where} command has \\%, which render_line "
                             "escapes itself; write a bare %")
        names.add(name)
        rows.append(row)
    return rows


def render_line(row, repo, home):
    """The crontab line of a row; % is escaped, as cron turns it into a
    newline."""
    path = ":".join([os.path.join(home, d) for d in PATH_DIRS]
                    + [PATH_SYSTEM])
    log = os.path.join(home, ".cache", "dcfs", row.log)
    body = (f"cd {shlex.quote(repo)} && PATH={shlex.quote(path)} "
            f"{row.command} >> {shlex.quote(log)} 2>&1"
            f"  {MARKER} {row.name}")
    return f"{row.schedule} " + body.replace("%", "\\%")


def managed_name(line):
    """The NAME of a line the installer wrote, else None. A comment that
    mentions the marker, or a marker not at the end, is not ours."""
    if line.lstrip().startswith("#"):
        return None
    found = MANAGED.search(line)
    return found.group(1) if found else None


def merge(existing, rows, repo, home):
    """Merges the rows into the existing crontab text.

    A marked line whose NAME is in the table is replaced where it stands (a
    second one is dropped), one whose NAME is not is dropped, every other line
    is kept, and new rows are appended. Returns (new text, clashes): the
    (row name, unmarked line) pairs that already run a row's command.
    """
    by_name = {row.name: row for row in rows}
    placed = set()
    lines = []
    clashes = []
    for line in existing.splitlines():
        name = managed_name(line)
        if name is None:
            lines.append(line)
            for row in rows:
                if (not line.lstrip().startswith("#")
                        and all(part in line for part in row.identity())):
                    clashes.append((row.name, line))
        elif name in by_name and name not in placed:
            placed.add(name)
            lines.append(render_line(by_name[name], repo, home))
    lines += [render_line(row, repo, home) for row in rows
              if row.name not in placed]
    return "\n".join(lines) + "\n", clashes


def usable_repo(path):
    """Whether cron may cd into `path`: a lane is gone when its work is
    merged, and a runfiles tree only exists while Bazel keeps it."""
    parts = path.split(os.sep)
    return "lanes" not in parts and not any(
        part.endswith(".runfiles") for part in parts)


def default_repo(script, environ):
    """The repository cron should cd into, or None when only a lane or a
    runfiles tree is known and --repo must say."""
    root = environ.get("BUILD_WORKSPACE_DIRECTORY") or os.path.dirname(
        os.path.dirname(os.path.dirname(os.path.abspath(script))))
    return root if usable_repo(root) else None


def read_crontab(program):
    """The installed crontab, or "" when the user has none. Both cron
    implementations exit 1 for any failure of -l, so only their "no crontab
    for USER" message means none; raises OSError for anything else."""
    done = subprocess.run([program, "-l"], capture_output=True, text=True,
                          check=False)
    if done.returncode == 0:
        return done.stdout
    if done.returncode == 1 and NO_CRONTAB.match(done.stderr):
        return ""
    raise OSError(f"{program} -l exited {done.returncode}: "
                  f"{done.stderr.strip()}")


def write_crontab(program, text):
    """Installs text as the user's crontab; raises OSError on failure."""
    done = subprocess.run([program, "-"], input=text, capture_output=True,
                          text=True, check=False)
    if done.returncode != 0:
        raise OSError(f"{program} - exited {done.returncode}: "
                      f"{done.stderr.strip()}")


def save_backup(directory, text):
    """Writes the old crontab to a new file of `directory`; its path."""
    os.makedirs(directory, exist_ok=True)
    stamp = datetime.datetime.now(datetime.timezone.utc).strftime(
        "%Y%m%dT%H%M%S%fZ")
    path = os.path.join(directory, f"crontab.before-{stamp}")
    descriptor = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL,
                         BACKUP_MODE)
    with os.fdopen(descriptor, "w", encoding="utf-8") as f:
        f.write(text)
    return path


def main(argv, out=None, err=None):
    out = out or sys.stdout
    err = err or sys.stderr
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--table", default=DEFAULT_TABLE)
    parser.add_argument("--repo")
    parser.add_argument("--home", default=os.path.expanduser("~"))
    parser.add_argument("--crontab", default="crontab")
    parser.add_argument("--backup-dir")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--dry-run", action="store_true")
    mode.add_argument("--check", action="store_true")
    args = parser.parse_args(argv)
    repo = (os.path.abspath(args.repo) if args.repo
            else default_repo(__file__, os.environ))
    if not repo:
        print("cron_install: this is a lane or a runfiles tree, not the "
              "main checkout; pass --repo", file=err)
        return 1
    backup_dir = args.backup_dir or os.path.join(args.home, ".cache", "dcfs")
    try:
        with open(args.table, encoding="utf-8") as f:
            rows = parse_table(f.read())
    except OSError as e:
        print(f"cron_install: cannot read the table: {e}", file=err)
        return 1
    except TableError as e:
        print(f"cron_install: {e}", file=err)
        return 1
    try:
        existing = read_crontab(args.crontab)
    except OSError as e:
        print(f"cron_install: the crontab: {e}", file=err)
        return 1
    text, clashes = merge(existing, rows, repo, args.home)
    for name, line in clashes:
        print(f"cron_install: unmanaged line runs {name}'s command; remove "
              f"it by hand: {line}", file=err)
    if clashes:
        return 1
    if args.dry_run:
        out.write(text)
        return 0
    if text.splitlines() == existing.splitlines():
        print("cron_install: already installed", file=out)
        return 0
    if args.check:
        print("cron_install: the installed crontab differs from the table",
              file=err)
        return 1
    try:
        if existing:
            print(f"cron_install: old crontab saved to "
                  f"{save_backup(backup_dir, existing)}", file=out)
        if read_crontab(args.crontab) != existing:
            print("cron_install: the crontab changed while it was being "
                  "merged; nothing written, run again", file=err)
            return 1
        write_crontab(args.crontab, text)
    except OSError as e:
        print(f"cron_install: the crontab: {e}", file=err)
        return 1
    print(f"cron_install: installed {len(rows)} jobs", file=out)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
