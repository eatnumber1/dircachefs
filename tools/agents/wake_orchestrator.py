#!/usr/bin/env python3
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Wake the current dcfs orchestrator from cron.

Usage: wake_orchestrator.py MESSAGE
       wake_orchestrator.py --drain-fd FD [--log LOG]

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

Without DCFS_DISPATCHER the message goes to Main's inbox (F972, Main 657:
"do as foremen's inboxes already do"): it is queued in main.inbox/ beside the
log (main_inbox.py) and the call returns, exit 0 once it is queued and 1 when
it could not be. If no drainer holds main.lock, the call first starts one,
detached (its own session, its output in main.drain.log, never waited on,
without the sender's own variables, inbox.SENDER_ONLY): this file with
--drain-fd, holding the lock. The drainer sends every queued message, oldest
first, as one batch through the switch file's route and deletes them once
the route succeeds. A failure leaves them, is logged, releases the lock and
ends the drainer; the sweep retries. After an empty listing the drainer
releases the lock and lists the inbox once more (the race with a new
message), and takes the lock again if a message came, as a foreman's drainer
does. The send has no bound: the drainer waits on its own child. A send that
never ends never blocks a sender, but its drainer holds the lock and so
Main's inbox: no later message is delivered until the drainer is killed.
Killing it frees the flock, and the next sweep starts a new drainer.
`tell.py Main` queues the same way, and `tell.py Main`
without a message, which the refresh's sweep-deferred runs, starts a drainer
for messages that wait: that is the retry. The model is
formal/main_inbox.tla. Delivery is at least once: a drainer that dies after
its send and before the delete leaves the batch for the next.

If delivery fails, or the switch file is missing or malformed, nothing else
starts: a second orchestrator could collide with the real one. The error is
logged; a dispatcher route's is printed to stderr as well, with exit status 1.
Every delivery is logged with a timestamp and the outcome.

DCFS_DISPATCHER, in the same two forms, replaces the switch file: a foreman
session sets it for the runs it launches, so their end resumes that session
and not the orchestrator. A malformed value is an error, not a fallback.
It also takes two forms the switch file does not, the routes of a persistent
coordinator (foreman_session.py) on the other two CLIs:

    claude <session id> <model>
    agy <conversation id> <model>

delivered with `claude -p --resume ID --model MODEL` and `agy --model MODEL
--conversation ID`, the model the coordinator was created with, in the
current directory, which must be the coordinator's lane (a Claude session is
stored per directory). A foreman session also sets DCFS_DISPATCHER_STATE, and
then a run's end goes through foreman_session.py, which knows lane and model.

A claude or agy route whose session has a state file (DCFS_DISPATCHER_STATE
when set, else a foreman-N.session.json beside the log with the same
`session` id) is not resumed here: the notice goes through foreman_session.py,
which queues it and starts a drainer only while it holds the session lock, so
a wake never runs a turn beside another (F539). The wake is then a send, which
formal/foreman_inbox.tla models as a sender; its bug `wakeNoLock` is the
lockless resume. Still lockless, `wakeNoLock` live there: a route with no state
file, resumed as above, and a `claude --resume ID` or `agy --conversation ID`
run by hand on a foreman session. A DCFS_DISPATCHER_STATE that is no file is an
error. A notice can reach the session twice, when the wake dies after the send
and before it deletes its `pending` file; it can repeat and must not be lost.

A notice that cannot be delivered to a DCFS_DISPATCHER route (an expired
`claude` login, say) is kept in the `pending` directory beside the log, one
file per route, and goes out first, in order, with the next notice to that
route, so the session that owns the route learns of every run that ended.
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
import inbox  # noqa: E402
import main_inbox  # noqa: E402

DEFAULT_SWITCH = "~/.config/dcfs/orchestrator"
DEFAULT_LOG = "~/.cache/dcfs/" + main_inbox.LOG_NAME
SWITCH_KINDS = ("opencode",)
ROUTE_KINDS = ("opencode", "claude", "agy")
# The routes of a persistent coordinator (foreman_session.py).
SESSION_KINDS = ("claude", "agy")
# Words after the kind: claude and agy routes name the model as well.
ROUTE_WORDS = {"opencode": 1, "claude": 2, "agy": 2}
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
        if kind in kinds and len(target.split()) == ROUTE_WORDS[kind]:
            return kind, target
    raise ValueError(
        f"malformed {source}: want 'claude-code <session name>' or "
        + " or ".join(f"'{k} <id>{' <model>' if k != 'opencode' else ''}'"
                      for k in kinds)
        + f", got {text!r}")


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
    if kind in SESSION_KINDS:
        # The flags of a foreman_session.py turn, from foreman.py. Imported
        # here: foreman.py is large and only these routes need it.
        import foreman
        target, model = target.split()
        if kind == "claude":
            argv = foreman.claude_command(
                "claude", model, None, False, resume=target)
            line = foreman.claude_user_line(message)
        else:
            argv = foreman.agy_command("agy", model, conversation=target)
            line = foreman.agy_user_line(message)
        rc, out = run(argv, line)
        failure = foreman.coordinator_error(kind, foreman.stream_events(out))
        if rc == 0 and not failure:
            return None
        return (f"{kind} resume {target} exited {rc}: "
                f"{failure or out.strip()}")
    rc, out = run(["opencode", "run", "--session", target, message], "")
    if rc == 0:
        return None
    return f"opencode run --session {target} exited {rc}: {out.strip()}"


def session_state(kind, target, session_dir):
    """The state file of the foreman session a `claude` or `agy` route names
    (foreman-N.session.json in `session_dir`, whose `session` is the route's
    id), or None."""
    if kind not in SESSION_KINDS or not session_dir:
        return None
    try:
        names = sorted(os.listdir(session_dir))
    except OSError:
        return None
    for name in names:
        if not name.endswith(".session.json"):
            continue
        path = os.path.join(session_dir, name)
        try:
            with open(path, encoding="utf-8") as f:
                state = json.load(f)
        except (OSError, ValueError):
            continue
        if isinstance(state, dict) and state.get("session") == \
                target.split()[0]:
            return path
    return None


def session_route(kind, target, session_dir, dispatcher_state):
    """(state file, error) of a dispatcher route: the foreman session's state
    file when the route is a persistent coordinator's and one is found, the
    DCFS_DISPATCHER_STATE first (it must be a file, else an error; unlike
    session_state it is the operator's explicit choice and its `session` is
    not compared with the route's id), then one beside the log; (None, None)
    when the route is resumed as before."""
    if kind not in SESSION_KINDS:
        return None, None
    if dispatcher_state:
        if os.path.isfile(dispatcher_state):
            return dispatcher_state, None
        return None, f"DCFS_DISPATCHER_STATE {dispatcher_state} is no file"
    return session_state(kind, target, session_dir), None


def send_to_session(state, message, run):
    """Sends `message` to the foreman session through foreman_session.py:
    it queues the notice and starts a drainer only while it holds the session
    lock, so no turn starts beside another (F539). Returns None on success,
    else the error text."""
    script = os.path.join(
        os.path.dirname(os.path.abspath(__file__)), "foreman_session.py")
    # A run's end is a verdict: the turn asks admission as a deciding job.
    rc, out = run(
        [sys.executable, "-I", script, "--deciding", state, message], "")
    if rc == 0:
        return None
    return f"foreman_session send to {state} exited {rc}: {out.strip()}"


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
         pending_dir=None, session_dir=None, dispatcher_state=None):
    """Delivers message; returns None on success, else the error text.

    With a dispatcher route and a pending_dir, notices kept by earlier failed
    deliveries to the route go first, and a failure keeps this one too.
    A route of a foreman session that has a state file in `session_dir` is
    sent through foreman_session.py and never resumed here: a resume would
    run a turn beside the drainer's. `dispatcher_state`
    (DCFS_DISPATCHER_STATE), when set, is that state file and must exist.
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
        state, error = None, None
        if dispatcher:
            state, error = session_route(
                kind, target, session_dir, dispatcher_state)
        if error is None:
            if state:
                error = send_to_session(state, "\n".join(notices), run)
            else:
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


def drain(lock, switch_path, log_path, run, now):
    """The drainer of Main's inbox, holding its lock `lock`: sends the
    queued messages through the switch route as one batch, oldest first,
    and deletes them once it succeeds, until a listing is empty; then
    releases the lock and lists once more, for a message queued since
    (formal/main_inbox.tla's Release and Relist). A failed send leaves the
    batch, is logged by wake, releases the lock and ends the drain, with no
    relist: the sweep retries. Returns whether every batch it sent was
    delivered."""
    paths = main_inbox.paths(os.path.dirname(log_path))
    while lock is not None:
        try:
            names = inbox.listing(paths)
            while names:
                texts = []
                for name in names:
                    with open(os.path.join(paths.inbox, name),
                              encoding="utf-8",
                              errors="surrogateescape") as f:
                        texts.append(f.read())
                if wake("\n".join(texts), switch_path, log_path, run,
                        now) is not None:
                    return False
                inbox.remove(paths, names)
                names = inbox.listing(paths)
        finally:
            os.close(lock)
        # A message linked after the last listing, whose sender found the
        # lock still held, is read by this listing's holder.
        if not inbox.listing(paths):
            return True
        lock = inbox.try_lock(paths)
    return True


USAGE = ("usage: wake_orchestrator.py MESSAGE\n"
         "       wake_orchestrator.py --drain-fd FD [--log LOG]")


def timestamp():
    return datetime.datetime.now().isoformat(timespec="seconds")


def main(argv, env, run, log_path, popen=subprocess.Popen):
    if argv in (["--help"], ["-h"]):
        print(USAGE)
        return 0
    switch = os.path.expanduser(
        env.get("DCFS_ORCHESTRATOR_FILE", DEFAULT_SWITCH))
    if argv[:1] == ["--drain-fd"] and len(argv) in (2, 4) and (
            len(argv) == 2 or argv[2] == "--log") and argv[1].isdigit():
        log = argv[3] if len(argv) == 4 else log_path
        try:
            return 0 if drain(int(argv[1]), switch, log, run,
                              timestamp) else 1
        except (OSError, ValueError) as e:
            # The wake log is where a drain's outcome is read; the drainer's
            # own output (main.drain.log) holds only what escapes this.
            append_log(log, f"{timestamp()} - drain of Main's inbox "
                       f"failed: {' '.join(str(e).split())}")
            return 1
    if len(argv) != 1:
        print(USAGE, file=sys.stderr)
        return 2
    if not env.get("DCFS_DISPATCHER"):
        try:
            main_inbox.send(argv[0], os.path.dirname(log_path), env,
                            popen=popen, log=log_path)
        except (OSError, ValueError) as e:
            print(f"wake_orchestrator: not queued for Main: {e}",
                  file=sys.stderr)
            return 1
        return 0
    error = wake(
        argv[0], switch, log_path, run, timestamp,
        dispatcher=env.get("DCFS_DISPATCHER"),
        pending_dir=os.path.join(os.path.dirname(log_path), "pending"),
        session_dir=os.path.dirname(log_path),
        dispatcher_state=env.get("DCFS_DISPATCHER_STATE"))
    if error is None:
        return 0
    print(f"wake_orchestrator: {error}", file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:], os.environ, run_process,
                  os.path.expanduser(DEFAULT_LOG)))
