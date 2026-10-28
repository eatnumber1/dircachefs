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

DCFS_DISPATCHER, in the same two forms, replaces the switch file: a foreman
session sets it for the runs it launches, so their end resumes that session
and not the orchestrator. A malformed value is an error, not a fallback.
It also takes two forms the switch file does not, the routes of a persistent
coordinator (foreman_session.py) on the other two CLIs:

    claude <session id>
    agy <conversation id>

delivered with `claude -p --resume ID` and `agy --conversation ID`, in the
current directory, which must be the coordinator's lane (a Claude session is
stored per directory). A foreman session also sets DCFS_DISPATCHER_STATE, and
then a run's end goes through foreman_session.py, which knows lane and model.

A notice that cannot be delivered to a DCFS_DISPATCHER route (an expired
`claude` login, say) is kept in the `pending` directory beside the log, one
file per route, and goes out first, in order, with the next notice to that
route, so the session that owns the route learns of every run that ended. The
orchestrator switch keeps nothing: cron mails its failure.
"""

import datetime
import fcntl
import json
import os
import subprocess
import sys
import urllib.parse

# python3 -I leaves the script's directory off sys.path:
# https://docs.python.org/3/using/cmdline.html#cmdoption-I
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dashboard_lanes  # noqa: E402

DEFAULT_SWITCH = "~/.config/dcfs/orchestrator"
DEFAULT_LOG = "~/.cache/dcfs/wake-orchestrator.log"
SWITCH_KINDS = ("opencode",)
ROUTE_KINDS = ("opencode", "claude", "agy")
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
    return parse_target(text, f"switch file {path}")


def parse_target(text, source, kinds=SWITCH_KINDS):
    """Parses a dispatcher route or the contents of the orchestrator switch."""
    kind, _, target = text.partition(" ")
    target = target.strip()
    # One line: the route goes into the one-line log entry.
    if "\n" not in text and "\r" not in text:
        if kind == "claude-code" and target:
            return kind, target
        if kind in kinds and target and len(target.split()) == 1:
            return kind, target
    raise ValueError(
        f"malformed {source}: want 'claude-code <session name>' or "
        + " or ".join(f"'{k} <id>'" for k in kinds)
        + f", got {text!r}")


def session_message(message):
    """The stream-json line both coordinator CLIs read as a user message."""
    return json.dumps({"type": "user", "message": {
        "role": "user", "content": message}}) + "\n"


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
    if kind in ("claude", "agy"):
        # The flags of a foreman_session.py turn, from foreman.py. Imported
        # here: foreman.py is large and only these routes need it.
        import foreman
        if kind == "claude":
            argv = foreman.claude_command(
                "claude", None, None, False, resume=target)
            line = session_message(message)
        else:
            argv = foreman.agy_command("agy", None, conversation=target)
            line = json.dumps({"event": "user",
                               "message": {"content": message}}) + "\n"
        rc, out = run(argv, line)
        events = []
        for text in out.splitlines():
            try:
                events.append(json.loads(text))
            except ValueError:
                continue
        failure = (foreman.claude_turn_error if kind == "claude"
                   else foreman.agy_turn_error)(
                       [e for e in events if isinstance(e, dict)])
        if rc == 0 and not failure:
            return None
        return (f"{kind} resume {target} exited {rc}: "
                f"{failure or out.strip()}")
    rc, out = run(["opencode", "run", "--session", target, message], "")
    if rc == 0:
        return None
    return f"opencode run --session {target} exited {rc}: {out.strip()}"


def append_log(log_path, line):
    os.makedirs(os.path.dirname(log_path), exist_ok=True)
    with open(log_path, "a") as f:
        f.write(line + "\n")


def read_pending(path):
    try:
        with open(path, encoding="utf-8") as f:
            lines = f.readlines()
    except FileNotFoundError:
        return []
    notices = []
    for index, line in enumerate(lines):
        if not line.strip():
            continue
        try:
            notices.append(json.loads(line))
        except ValueError:
            # Writers before atomic replacement could leave a partial last
            # record on a crash; do not let that tail block complete notices.
            if index == len(lines) - 1 and not line.endswith("\n"):
                break
            raise
    return notices


def write_pending(path, notices):
    if not notices:
        try:
            os.remove(path)
        except FileNotFoundError:
            pass
        return
    dashboard_lanes.write_atomic(
        path, "".join(json.dumps(notice) + "\n" for notice in notices))


def wake(message, switch_path, log_path, run, now, dispatcher=None,
         pending_dir=None):
    """Delivers message; returns None on success, else the error text.

    With a dispatcher route and a pending_dir, notices kept by earlier failed
    deliveries to the route go first, and a failure keeps this one too.
    """
    pending_path = None
    lock = None
    notices = [message]
    kept = False
    try:
        if dispatcher:
            kind, target = parse_target(
                dispatcher, "DCFS_DISPATCHER", ROUTE_KINDS)
            if pending_dir:
                os.makedirs(pending_dir, exist_ok=True)
                name = urllib.parse.quote(f"{kind} {target}", safe="")
                pending_path = os.path.join(pending_dir, name + ".jsonl")
                # flock(2): two runs may end at once; no polling.
                lock = open(pending_path + ".lock", "a", encoding="utf-8")
                fcntl.flock(lock, fcntl.LOCK_EX)
                notices = read_pending(pending_path) + [message]
                # Keep notices on disk until delivery succeeds; a crash after
                # delivery can repeat them, but must not lose them.
                write_pending(pending_path, notices)
                kept = True
        else:
            kind, target = parse_switch(switch_path)
        error = deliver(kind, target, "\n".join(notices), run)
        route = f"{kind} {target}"
        if pending_path and error is None:
            write_pending(pending_path, [])
            kept = False
    except (ValueError, OSError) as e:
        error, route = str(e), "-"
    finally:
        if lock:
            lock.close()
    if error is not None:
        if kept:
            error += (f" ({len(notices)} notice(s) kept in {pending_path} "
                      "for the next delivery)")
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


USAGE = "usage: wake_orchestrator.py MESSAGE"


def main(argv, env, run, log_path):
    if argv in (["--help"], ["-h"]):
        print(USAGE)
        return 0
    if len(argv) != 1:
        print(USAGE, file=sys.stderr)
        return 2
    switch = os.path.expanduser(
        env.get("DCFS_ORCHESTRATOR_FILE", DEFAULT_SWITCH))
    error = wake(
        argv[0], switch, log_path, run,
        lambda: datetime.datetime.now().isoformat(timespec="seconds"),
        dispatcher=env.get("DCFS_DISPATCHER"),
        pending_dir=os.path.join(os.path.dirname(log_path), "pending"))
    if error is None:
        return 0
    print(f"wake_orchestrator: {error}", file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:], os.environ, run_process,
                  os.path.expanduser(DEFAULT_LOG)))
