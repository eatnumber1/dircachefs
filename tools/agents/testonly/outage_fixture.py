# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Repositories and subprocess instrumentation for the outage-row tests
(F1233)."""

import os
import subprocess


def git(repo, *args):
    """Runs git -C repo with args, failing the test on a nonzero exit."""
    subprocess.run(["git", "-C", repo, *args], check=True,
                   capture_output=True, text=True)


def row_tsv(row_id, owner, trigger, status, what="an outage",
            date="2026-11-24"):
    """The one line of follow-up row `row_id`'s file: the six columns in
    followups.COLUMNS order."""
    return "\t".join([row_id, date, owner, trigger, what, status])


def write_row(main, row, line):
    """Writes `line` as row's file in main's followups directory. line is
    text or bytes, including bytes that are not UTF-8."""
    path = os.path.join(main, "docs", "plan", "followups", row + ".tsv")
    if isinstance(line, bytes):
        with open(path, "wb") as f:
            f.write(line)
    else:
        with open(path, "w", encoding="utf-8") as f:
            f.write(line + "\n")


def _rows_repo(root, rows, layout):
    """A main repository containing each (row id, complete line) of rows."""
    main = os.path.join(root, "main")
    tools = os.path.join(main, *layout, "tools", "agents")
    os.makedirs(tools, exist_ok=True)
    directory = os.path.join(main, "docs", "plan", "followups")
    os.makedirs(directory, exist_ok=True)
    git(main, "init", "-q", "-b", "main")
    git(main, "config", "user.email", "t@example.com")
    git(main, "config", "user.name", "T")
    git(main, "config", "commit.gpgsign", "false")
    for row_id, line in rows:
        write_row(main, row_id, line)
    git(main, "add", "docs")
    git(main, "commit", "-q", "-m", "rows")
    return main, tools


def main_repo(root, rows, layout=("lanes", "lane-1"), triggers=None):
    """A main repository of (row id, status) pairs; returns (main, tools).

    The tools belong to the checkout at layout within that repository. The
    fourth column starts with OUTAGE unless triggers overrides it by row id.
    """
    triggers = triggers or {}
    lines = [
        (row, row_tsv(row, "Erlang", triggers.get(row, "OUTAGE: an outage"),
                      status, date="2026-11-19"))
        for row, status in rows
    ]
    return _rows_repo(root, lines, layout)


def rows_repo(root, rows, layout=("lanes", "lane-1")):
    """The tools of a main repository of (row id, complete line) pairs.

    A line may be bytes, including bytes that are not UTF-8, and may contain
    further lines. The repository is read through the tools seam, never from
    the live checkout's rows.
    """
    return _rows_repo(root, rows, layout)[1]


def counting_run(calls):
    """A subprocess.run replacement that records each argv and delegates."""
    real = subprocess.run

    def counting(cmd, **kwargs):
        calls.append(cmd)
        return real(cmd, **kwargs)

    return counting
