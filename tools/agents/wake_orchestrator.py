#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Wake the current dcfs orchestrator from cron.

Usage: wake_orchestrator.py MESSAGE

The current orchestrator is named by a one-line switch file,
~/.config/dcfs/orchestrator (or $DCFS_ORCHESTRATOR_FILE):

    claude-code <session name>
    opencode <session id>

claude-code: a headless `claude -p --model haiku` delivers MESSAGE to the
named session with ListAgents and SendMessage. The prompt goes on stdin:
--allowedTools takes several values and swallowed a prompt given as an
argument (`claude --help`, --allowedTools <tools...>). Success is WAKE-SENT
in its output.
opencode: `opencode run --session <id> MESSAGE` (`opencode run --help`).

If delivery fails, or the switch file is missing or malformed, nothing else
starts: a second orchestrator could collide with the real one. The error is
logged and printed to stderr and the exit status is 1, so cron mails it.
Every call is logged with a timestamp and the outcome.
"""

import datetime
import os
import subprocess
import sys

DEFAULT_SWITCH = "~/.config/dcfs/orchestrator"
DEFAULT_LOG = "~/.cache/dcfs/wake-orchestrator.log"
SENT = "WAKE-SENT"
FAILED = "WAKE-FAILED"


def run_process(argv, stdin):
    try:
        done = subprocess.run(
            argv, input=stdin, stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT, text=True, check=False)
    except OSError as e:
        return 127, str(e)
    return done.returncode, done.stdout


def parse_switch(path):
    """Returns (kind, target), or raises ValueError naming the problem."""
    try:
        with open(path) as f:
            text = f.read().strip()
    except OSError as e:
        raise ValueError(f"cannot read switch file {path}: {e}")
    kind, _, target = text.partition(" ")
    target = target.strip()
    # One line: the route goes into the one-line log entry.
    if "\n" not in text and "\r" not in text:
        if kind == "claude-code" and target:
            return kind, target
        if kind == "opencode" and target and len(target.split()) == 1:
            return kind, target
    raise ValueError(
        f"malformed switch file {path}: want 'claude-code <session name>' "
        f"or 'opencode <session id>', got {text!r}")


def claude_prompt(session, message):
    return (
        "Use ListAgents, then SendMessage to deliver the text after "
        f"MESSAGE: verbatim to the session named '{session}'. Do nothing "
        f"else. Print {SENT} if it was delivered, {FAILED} otherwise. "
        f"MESSAGE: {message}")


def deliver(kind, target, message, run):
    """Returns None on success, else the error text."""
    if kind == "claude-code":
        rc, out = run(
            ["claude", "-p", "--model", "haiku",
             "--allowedTools=ListAgents,SendMessage"],
            claude_prompt(target, message))
        if rc == 0 and SENT in out.splitlines():
            return None
        return (f"claude-code send to {target!r} gave no {SENT} "
                f"(exit {rc}): {out.strip()}")
    rc, out = run(["opencode", "run", "--session", target, message], "")
    if rc == 0:
        return None
    return f"opencode run --session {target} exited {rc}: {out.strip()}"


def append_log(log_path, line):
    os.makedirs(os.path.dirname(log_path), exist_ok=True)
    with open(log_path, "a") as f:
        f.write(line + "\n")


def wake(message, switch_path, log_path, run, now):
    """Delivers message; returns None on success, else the error text."""
    try:
        kind, target = parse_switch(switch_path)
        error = deliver(kind, target, message, run)
        route = f"{kind} {target}"
    except ValueError as e:
        error, route = str(e), "-"
    if error is not None:
        # One log line per call: child output spans lines.
        error = " ".join(error.split())
    outcome = "ok" if error is None else f"failed: {error}"
    try:
        append_log(log_path, f"{now()} {route} {message!r} {outcome}")
    except OSError as e:
        # A delivery that succeeded stays a success; one that failed gains
        # the reason the log is missing it.
        print(f"wake_orchestrator: cannot write log {log_path}: {e}",
              file=sys.stderr)
        if error is not None:
            error += f" (and the log is unwritable: {e})"
    return error


def main(argv, env, run, log_path):
    if len(argv) != 1:
        print("usage: wake_orchestrator.py MESSAGE", file=sys.stderr)
        return 2
    switch = os.path.expanduser(
        env.get("DCFS_ORCHESTRATOR_FILE", DEFAULT_SWITCH))
    error = wake(argv[0], switch, log_path, run,
                 lambda: datetime.datetime.now().isoformat(timespec="seconds"))
    if error is None:
        return 0
    print(f"wake_orchestrator: {error}", file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:], os.environ, run_process,
                  os.path.expanduser(DEFAULT_LOG)))
