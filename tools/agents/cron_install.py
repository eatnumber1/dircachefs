#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Install tools/agents/cron.tsv into the user's crontab.

Usage: cron_install.py [--dry-run | --check] [--table PATH] [--repo DIR]
                       [--home DIR] [--crontab PROGRAM]

The table has one row per job, tab-separated: NAME, a five-field SCHEDULE,
COMMAND (run from the repository root, so it names tools/... paths), and LOG
(a file name under ~/.cache/dcfs, to which stdout and stderr are appended).
Blank lines and lines starting with # are ignored.

Each job becomes one crontab line ending in the marker `# dcfs-cron: NAME`.
The installer owns the lines that carry the marker and no others: it
replaces or removes them, keeps every other line as it is, and is idempotent.
If another line already runs a table command, it refuses and names the line,
so a job never runs twice; remove that line by hand once.

--dry-run prints the crontab it would write; --check exits 1 when the
installed crontab differs from the table. Neither writes anything.
"""

import argparse
import os
import shlex
import subprocess
import sys

MARKER = "# dcfs-cron:"
PATH_DIRS = (".local/bin", ".npm-packages/bin")
PATH_SYSTEM = "/usr/local/bin:/usr/bin:/bin"
DEFAULT_TABLE = os.path.join(
    os.path.dirname(os.path.abspath(__file__)), "cron.tsv")
FIELDS = 4
SCHEDULE_FIELDS = 5


class TableError(Exception):
    """The table is malformed; the message names the line."""


class Row:
    def __init__(self, name, schedule, command, log):
        self.name = name
        self.schedule = schedule
        self.command = command
        self.log = log

    def identity(self):
        """What an unmanaged line must not contain: the script and, when the
        first argument is a bare word, that argument."""
        words = shlex.split(self.command)
        script = next(w for w in words if w.endswith(".py"))
        index = words.index(script)
        key = [script]
        if index + 1 < len(words) and words[index + 1].isalpha():
            key.append(words[index + 1])
        return " ".join(key)


def parse_table(text):
    """The rows of a table text; raises TableError naming the line."""
    rows = []
    names = set()
    for number, line in enumerate(text.splitlines(), 1):
        if not line.strip() or line.startswith("#"):
            continue
        fields = line.split("\t")
        where = f"table:{number}:"
        if len(fields) != FIELDS:
            raise TableError(f"{where} {FIELDS} fields wanted, got {len(fields)}")
        name, schedule, command, log = fields
        if not name or any(c.isspace() for c in name):
            raise TableError(f"{where} name {name!r} is empty or has space")
        if len(schedule.split()) != SCHEDULE_FIELDS:
            raise TableError(f"{where} schedule {schedule!r} is not "
                             f"{SCHEDULE_FIELDS} fields")
        if not command.strip():
            raise TableError(f"{where} command is empty")
        if not log or "/" in log:
            raise TableError(f"{where} log {log!r} must be a file name")
        if name in names:
            raise TableError(f"{where} duplicate name {name}")
        names.add(name)
        rows.append(Row(name, schedule, command, log))
    return rows


def render_line(row, repo, home):
    """The crontab line of a row; % is escaped, as cron turns it into a
    newline."""
    path = ":".join([os.path.join(home, d) for d in PATH_DIRS]
                    + [PATH_SYSTEM])
    log = os.path.join(home, ".cache", "dcfs", row.log)
    body = (f"cd {repo} && PATH={path} {row.command} >> {log} 2>&1"
            f"  {MARKER} {row.name}")
    return f"{row.schedule} " + body.replace("%", "\\%")


def merge(existing, rows, repo, home):
    """(new crontab text, unmanaged lines that duplicate a row)."""
    kept = [line for line in existing.splitlines() if MARKER not in line]
    clashes = []
    for row in rows:
        for line in kept:
            if not line.startswith("#") and row.identity() in line:
                clashes.append((row.name, line))
    lines = kept + [render_line(row, repo, home) for row in rows]
    return "\n".join(lines) + "\n", clashes


def read_crontab(program):
    """The installed crontab; "" when the user has none (crontab -l exits 1
    then). Raises OSError for anything else."""
    done = subprocess.run([program, "-l"], capture_output=True, text=True,
                          check=False)
    if done.returncode == 1:
        return ""
    if done.returncode != 0:
        raise OSError(f"{program} -l exited {done.returncode}: "
                      f"{done.stderr.strip()}")
    return done.stdout


def write_crontab(program, text):
    done = subprocess.run([program, "-"], input=text, capture_output=True,
                          text=True, check=False)
    if done.returncode != 0:
        raise OSError(f"{program} - exited {done.returncode}: "
                      f"{done.stderr.strip()}")


def main(argv, out=None, err=None):
    out = out or sys.stdout
    err = err or sys.stderr
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--table", default=DEFAULT_TABLE)
    parser.add_argument("--repo", default=os.path.dirname(os.path.dirname(
        os.path.dirname(os.path.abspath(__file__)))))
    parser.add_argument("--home", default=os.path.expanduser("~"))
    parser.add_argument("--crontab", default="crontab")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--dry-run", action="store_true")
    mode.add_argument("--check", action="store_true")
    args = parser.parse_args(argv)
    try:
        with open(args.table, encoding="utf-8") as f:
            rows = parse_table(f.read())
    except OSError as e:
        print(f"cron_install: cannot read {args.table}: {e}", file=err)
        return 1
    except TableError as e:
        print(f"cron_install: {e}", file=err)
        return 1
    try:
        existing = read_crontab(args.crontab)
    except OSError as e:
        print(f"cron_install: crontab: {e}", file=err)
        return 1
    text, clashes = merge(existing, rows, args.repo, args.home)
    for name, line in clashes:
        print(f"cron_install: unmanaged line runs {name}'s command; remove "
              f"it by hand: {line}", file=err)
    if clashes:
        return 1
    if args.dry_run:
        out.write(text)
        return 0
    if text == existing:
        print("cron_install: already installed", file=out)
        return 0
    if args.check:
        print("cron_install: the installed crontab differs from the table",
              file=err)
        return 1
    try:
        write_crontab(args.crontab, text)
    except OSError as e:
        print(f"cron_install: crontab: {e}", file=err)
        return 1
    print(f"cron_install: installed {len(rows)} jobs", file=out)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
