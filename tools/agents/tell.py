# SPDX-License-Identifier: MIT
"""Queues a message in another foreman's inbox, by name (F522).

    tell.py NAME MESSAGE
    tell.py Main [MESSAGE]

NAME is a foreman's name from the table of docs/plan/efforts/README.md
(Hopper, Lamport, ...), or its `foreman-N`. Every coordinator in the table is
reached the same way, through its inbox, headless or interactive (F1299): the
sender never picks the transport. A coordinator marked interactive
(`"mode": "interactive"` in its session file, set by hand) is a live Claude
Code session of russ's; no drainer reads its inbox, its hooks do (`tell.py
--hook`, below), and tell says who reads the message:
  queued; ... woken to read it      exit 0: its watcher holds STATE.watch
  queued; ... when its turn ends    exit 0: its watcher fired for a CLI that
                                    lives, whose Stop hook reads the inbox
  queued, but nothing wakes ...     exit 4: the session is closed, or idle
                                    past its watcher; read at russ's next
                                    prompt there, or by a drainer once the
                                    session is headless again
A headless coordinator's message is read by the drainer foreman_session.py
starts: exit 0.
NAME "Main" (any case) is Main's session, not a foreman (F972): the message,
prefixed "<Sender> (foreman-N) to Main: ", is queued in Main's inbox beside
the wake log, and a drainer is started if none holds its lock, which sends it
through wake_orchestrator.py's switch route; tell exits once it is queued,
0, and non-zero only when it could not be queued (Main 657: "do as foremen's
inboxes already do"). The drainer starts without DCFS_DISPATCHER and
DCFS_DISPATCHER_STATE, which a foreman's turn sets to its own session.
"tell.py Main" without a message is a sweep: it starts a drainer if messages
wait and none holds the lock.
Otherwise the message goes through foreman_session.py to
~/.cache/dcfs/foreman-N.session.json, the way every message between
foremen travels (docs/rules/process/escalate-to-main.md); Main does not
relay them. A name the table does not list is refused (exit 2) and the
valid ones are listed. See README.md in this directory ("tell").

    tell.py --hook prompt|stop|watch|end

The hooks proposed for .claude/settings.json
(docs/plan/notes/live-reader-hooks-2026-12-01.md), which once applied every
Claude Code session in the repository runs: the reader of an interactive
coordinator's inbox (formal/foreman_inbox_live.tla). Each reads the hook's
JSON on stdin and ends at once, having done nothing, unless its `session_id`
is the `session` of the session file of a coordinator of the efforts table
marked interactive: russ's own sessions, a headless turn and a worker are
untouched, and an input or a table that cannot be read fails closed.
`prompt` (UserPromptSubmit) and `stop`
(Stop) take the session lock without waiting (none while a drainer holds it),
delete the batch the last of them gave the same CLI process (its model has
read it: the CLI runs the next hook only after), and give the CLI every
message still queued, tagged when it may repeat one an ended CLI process was
given: as additionalContext, or at Stop as a block whose reason is the batch
(not while the CLI already continues for a Stop hook). `watch` (asyncRewake,
at SessionStart, UserPromptSubmit and Stop) holds STATE.watch, waits on the
inbox (inotify) and on the CLI's exit (a pidfd) and, when a message is queued
that no batch holds, exits 2, which wakes an idle CLI; its turn's Stop hook
then gives the message. `end` (SessionEnd: /clear, /resume, exit) ends the
watcher of the same CLI, which a CLI that lives on would not end.
"""

import argparse
import ctypes
import fcntl
import json
import os
import re
import select
import shlex
import struct
import subprocess
import sys
import time

# python3 -I leaves the script's directory off sys.path:
# https://docs.python.org/3/using/cmdline.html#cmdoption-I
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import admission_policy  # noqa: E402
import inbox  # noqa: E402
import liveness_scan  # noqa: E402
import main_inbox  # noqa: E402

# `Hopper (was foreman-5)` or `Church (foreman-14; ...)`.
ROW = re.compile(
    r"^\|[^|]*\|\s*([A-Za-z][A-Za-z-]*)\s*\((?:was )?foreman-(\d+)")
DEFAULT_EFFORTS = os.path.join(
    os.path.dirname(os.path.dirname(os.path.dirname(
        os.path.abspath(__file__)))), "docs", "plan", "efforts", "README.md")
DEFAULT_STATE_DIR = "~/.cache/dcfs"


def foremen(text):
    """{lower-case name: number} from the rows of the efforts table that name
    a foreman as `Name (was foreman-N ...)` or `Name (foreman-N; ...)`."""
    found = {}
    for line in text.splitlines():
        match = ROW.match(line)
        if match:
            found[match.group(1).lower()] = int(match.group(2))
    return found


# The name admission is given for a coordinator the roster does not name: it
# is in no class list, so class 3.
UNKNOWN_COORDINATOR = "unknown"


def foreman_number(state_path):
    """The decimal N of a foreman-N session file's basename, else None."""
    match = re.match(r"foreman-(\d+)\.", os.path.basename(state_path))
    return match.group(1) if match else None


def coordinator_name(state_path, efforts=None):
    """The lower-case name the efforts roster gives the coordinator whose
    session file is `state_path` (foreman-N.session.json), or None: a file
    with no foreman number, a roster that cannot be read or one with no row
    for N."""
    number = foreman_number(state_path)
    if number is None:
        return None
    try:
        with open(efforts or DEFAULT_EFFORTS, encoding="utf-8") as f:
            names = foremen(f.read())
    except (OSError, ValueError, AttributeError, TypeError):
        return None
    return next((name for name, foreman in names.items()
                 if foreman == int(number)), None)


MAIN = "main"


def sender_label(environ, efforts=None):
    """`Erlang (foreman-20)`: the foreman whose session file
    DCFS_DISPATCHER_STATE names, through the efforts roster; "unknown" when
    the variable is unset, names no foreman-N file or the roster has no row
    for N."""
    state = environ.get("DCFS_DISPATCHER_STATE")
    name = coordinator_name(state, efforts) if state else None
    if not name:
        return UNKNOWN_COORDINATOR
    number = foreman_number(state)
    return "%s (foreman-%s)" % (name.capitalize(), number)


def tell_main(args, environ, stderr, popen):
    """Queues args.message in Main's inbox and starts its drainer if none
    holds the lock (main_inbox.send); returns 0 once queued,
    1 when it could not be. No message is a sweep."""
    message = args.message
    if message is not None:
        sender = args.sender or sender_label(environ, args.efforts)
        message = "%s to Main: %s" % (sender, message)
    try:
        main_inbox.send(
            message, os.path.expanduser(args.state_dir), environ,
            shlex.split(args.wake_cmd) if args.wake_cmd else None,
            popen, stderr)
    except (OSError, ValueError) as error:
        print("tell: Main's inbox did not take the message (%s): say it in "
              "your turn text" % error, file=stderr)
        return 1
    return 0


# The tag of a message an ended reader was given and may not have acted on;
# foreman_session.py's drainer tags with it too.
MAY_REPEAT = ("may repeat one you already read; if you acted on it, do not "
              "act again")
# The live reader's files beside STATE: the batch the last reader hook gave
# and the CLI process it gave it to; the watcher's lock; and the CLI its last
# wake was for.
HOOK_RECORD = ".hook"
WATCH_LOCK = ".watch"
WATCH_FIRED = ".watch.fired"
# The running watcher, {cli, nonce}, and the end hook's word to it, {nonce}.
WATCH_OWNER = ".watch.owner"
WATCH_END = ".watch.end"
# The watcher hook's timeout in the proposed hooks: 14 days, under the
# 2^31 - 1 ms (24.8 days) a JavaScript timer holds (MDN, setTimeout(),
# "Maximum delay value"). The CLI enforces it on an asyncRewake hook (the
# hooks reference, "Run hooks in the background"), so the watcher leaves a
# minute before.
WATCH_TIMEOUT = 14 * 24 * 3600
WATCH_SECONDS = WATCH_TIMEOUT - 60
# The processes between the CLI and its hook: the hooks reference runs a
# command hook through a shell.
SHELLS = frozenset(("sh", "bash", "dash", "zsh"))
# include/uapi/linux/inotify.h (Linux v6.8): a name linked into the inbox
# (linkat) is IN_CREATE, one renamed into it IN_MOVED_TO. man 7 inotify: "a
# buffer of size sizeof(struct inotify_event) + NAME_MAX + 1 will be
# sufficient to read at least one event".
IN_MOVED_TO = 0x00000080
IN_CREATE = 0x00000100
# struct inotify_event (man 7 inotify): wd, mask, cookie, len, then len bytes
# of name, NUL-padded. A read returns whole events, as many as fit.
INOTIFY_EVENT = struct.Struct("iIII")
INOTIFY_READ_SIZE = 64 * (INOTIFY_EVENT.size + 255 + 1)
# man 3 dlopen: a NULL filename's handle searches the C library among the
# objects loaded at startup; use_errno keeps errno (the ctypes docs).
LIBC = ctypes.CDLL(None, use_errno=True)


def proc_stat(pid):
    """The fields of /proc/PID/stat after the command name (man 5 proc:
    field 3, state, first), and the command name; None for no process."""
    try:
        with open("/proc/%d/stat" % pid, encoding="utf-8",
                  errors="replace") as f:
            stat = f.read()
    except OSError:
        return None
    return stat.rsplit(")", 1)[1].split(), stat[stat.index("(") + 1:
                                                 stat.rindex(")")]


def process_identity(pid):
    """[pid, start time] of a live process (man 5 proc, /proc/pid/stat
    field 22, starttime): a pid is reused, the pair is not."""
    stat = proc_stat(pid)
    return None if stat is None else [pid, int(stat[0][19])]


def cli_process():
    """The pid of the Claude Code CLI that runs this hook: the nearest
    ancestor that is no shell."""
    pid = os.getppid()
    while pid > 1:
        stat = proc_stat(pid)
        if stat is None or stat[1] not in SHELLS:
            return pid
        pid = int(stat[0][1])
    return pid


def coordinator_state(state_dir, efforts, session):
    """The session file of the coordinator of the efforts table that is
    marked interactive and names `session`, or None: a session that is no
    non-empty string, a table that cannot be read, or no such coordinator.
    The hooks reference names a session by the input's session_id
    (https://code.claude.com/docs/en/hooks, "Common input fields":
    "Current session identifier")."""
    if not isinstance(session, str) or not session:
        return None
    try:
        with open(efforts, encoding="utf-8") as f:
            table = foremen(f.read())
    except (OSError, ValueError):
        return None
    for number in sorted(set(table.values())):
        path = os.path.join(state_dir, "foreman-%d.session.json" % number)
        state = read_json(path)
        if state.get("mode") == "interactive" and \
                state.get("session") == session:
            return path
    return None


def read_json(path):
    """The JSON object in `path`, or {}."""
    try:
        with open(path, encoding="utf-8") as f:
            value = json.load(f)
    except (OSError, ValueError):
        return {}
    return value if isinstance(value, dict) else {}


def given(state, cli):
    """The names the last reader hook gave the CLI process `cli`."""
    record = read_json(state + HOOK_RECORD)
    return set(record.get("names", ())) if record.get("cli") == cli else set()


def read_mark(state):
    try:
        with open(state + ".mark", encoding="utf-8") as f:
            return set(f.read().split())
    except FileNotFoundError:
        return set()


def batch_text(paths, state, names, repeated):
    """One block per message, as a drainer's turn prompt has them
    (foreman_session.prompt_of)."""
    blocks = []
    for name in names:
        with open(os.path.join(paths.inbox, name), encoding="utf-8",
                  errors="surrogateescape") as f:
            blocks.append("message %d%s:\n%s" % (
                int(name), " " + MAY_REPEAT if name in repeated else "",
                f.read()))
    return "\n\n".join([
        "tell: the inbox of your coordinator session (%s) holds these "
        "messages, sent to you with tools/agents/tell.py; they count as read "
        "once you have them, so act on them as on a turn's" % state]
        + blocks)


def read_live(state, cli, give):
    """The reader hook (the model's Confirm and Deliver): deletes the batch
    the last reader hook gave the CLI process `cli`, then, when `give`,
    records and marks every message left and returns their text; None when
    it gives nothing. A drainer holding the session lock reads instead."""
    paths = inbox.Paths(state)
    lock = inbox.try_lock(paths)
    if lock is None:
        return None
    try:
        confirm = given(state, cli)
        held = sorted(name for name in confirm
                      if os.path.exists(os.path.join(paths.inbox, name)))
        if held:
            inbox.remove(paths, held)
        mark = read_mark(state) - confirm
        names = [name for name in inbox.listing(paths)
                 if name not in confirm]
        if give and names:
            inbox.write_durably(state + ".mark",
                                "".join(name + "\n" for name in names))
            inbox.write_durably(state + HOOK_RECORD,
                                json.dumps({"names": names, "cli": cli}))
            return batch_text(paths, state, names, mark)
        if confirm:
            if mark:
                inbox.write_durably(state + ".mark", "".join(
                    name + "\n" for name in sorted(mark)))
            elif os.path.exists(state + ".mark"):
                os.unlink(state + ".mark")
            os.unlink(state + HOOK_RECORD)
            inbox.fsync_directory(os.path.dirname(state))
        return None
    finally:
        os.close(lock)


def wake(state, cli, stderr):
    """Whether messages wait that no batch of `cli` holds; if so, records
    the wake for tell's report (WATCH_FIRED) and says so on `stderr`, which
    the CLI shows its model (asyncRewake). The text names no message: the
    Stop hook gives them."""
    waiting = [name for name in inbox.listing(inbox.Paths(state))
               if name not in given(state, cli)]
    if not waiting:
        return False
    inbox.write_durably(state + WATCH_FIRED, json.dumps({"cli": cli}))
    print("tell: %d message(s) wait in your coordinator inbox (%s); they "
          "arrive when this turn ends" % (len(waiting), state), file=stderr)
    return True


def add_watch(notify, path, mask):
    if LIBC.inotify_add_watch(notify, os.fsencode(path), mask) < 0:
        raise OSError(ctypes.get_errno(), "inotify_add_watch")


def event_names(data):
    """The names of the inotify events in `data` (man 7 inotify)."""
    names, at = [], 0
    while at + INOTIFY_EVENT.size <= len(data):
        length = INOTIFY_EVENT.unpack_from(data, at)[3]
        at += INOTIFY_EVENT.size
        names.append(data[at:at + length].rstrip(b"\0"))
        at += length
    return names


def unlink_if(path, key, value):
    """Removes `path` when its JSON names `value` under `key`."""
    if read_json(path).get(key) == value:
        try:
            os.unlink(path)
        except FileNotFoundError:
            pass


def watch(state, cli, seconds, stderr):
    """The watcher hook: 2 once a message waits that no batch holds, else 0
    when the CLI exits, the end hook of its CLI runs (its session ended),
    another watcher runs, or `seconds` pass. It lets go of STATE.watch
    before its last look, so that a sender that found the lock held has its
    message seen."""
    lock = os.open(state + WATCH_LOCK, os.O_RDWR | os.O_CREAT | os.O_CLOEXEC,
                   0o600)
    try:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except BlockingIOError:
        os.close(lock)
        return 0
    deadline = time.monotonic() + seconds
    # Names this watcher to the end hook: an end record of an earlier
    # watcher, of a session of this CLI that ended before it, has another.
    nonce = os.urandom(16).hex()
    end_name = os.fsencode(os.path.basename(state + WATCH_END))
    notify = pidfd = None
    try:
        notify = LIBC.inotify_init1(os.O_CLOEXEC)
        if notify < 0:
            raise OSError(ctypes.get_errno(), "inotify_init1")
        os.makedirs(inbox.Paths(state).inbox, exist_ok=True)
        add_watch(notify, inbox.Paths(state).inbox, IN_CREATE | IN_MOVED_TO)
        # The end record is renamed into place (inbox.write_durably).
        add_watch(notify, os.path.dirname(state), IN_MOVED_TO)
        # Bazel's hermetic Python has no os.pidfd_open: the raw syscall.
        try:
            pidfd = liveness_scan.syscall(liveness_scan.SYS_PIDFD_OPEN,
                                          cli[0], 0)
        except ProcessLookupError:
            return 0
        if process_identity(cli[0]) != cli:
            return 0
        inbox.write_durably(state + WATCH_OWNER,
                            json.dumps({"cli": cli, "nonce": nonce}))
        first = True
        while True:
            if wake(state, cli, stderr):
                return 2
            if first:
                # The last wake was served: its turn's Stop hook ran, or
                # this watcher would not hold the lock.
                first = False
                try:
                    os.unlink(state + WATCH_FIRED)
                except FileNotFoundError:
                    pass
            left = deadline - time.monotonic()
            if left <= 0:
                break
            ready = select.select([notify, pidfd], [], [], left)[0]
            if pidfd in ready:
                return 0
            if end_name in event_names(os.read(notify, INOTIFY_READ_SIZE)) \
                    and read_json(state + WATCH_END).get("nonce") == nonce:
                return 0
    finally:
        for fd in (notify, pidfd):
            if fd is not None and fd >= 0:
                os.close(fd)
        # This watcher holds the lock: no other writes these.
        unlink_if(state + WATCH_END, "nonce", nonce)
        unlink_if(state + WATCH_OWNER, "nonce", nonce)
        os.close(lock)
    return 2 if wake(state, cli, stderr) else 0


def end(state, cli):
    """The end hook: tells the watcher of the CLI process `cli`, if one
    runs, that its session ended (SessionEnd: "Runs when a Claude Code
    session ends", hooks reference, "SessionEnd"). After /clear or /resume
    the CLI lives on, and so would its watcher."""
    owner = read_json(state + WATCH_OWNER)
    if owner.get("cli") == cli and isinstance(owner.get("nonce"), str):
        inbox.write_durably(state + WATCH_END,
                            json.dumps({"nonce": owner["nonce"]}))


def hook(argv, stdout, stderr, stdin):
    """tell.py --hook EVENT: see the module docstring. Exits 0 but for the
    watcher's wake (2); an error is named on stderr and gives nothing."""
    parser = argparse.ArgumentParser(prog="tell.py --hook")
    parser.add_argument("event", choices=("prompt", "stop", "watch", "end"))
    parser.add_argument("--state-dir", default=DEFAULT_STATE_DIR)
    parser.add_argument("--efforts", default=DEFAULT_EFFORTS)
    parser.add_argument("--cli-pid", type=int, default=None,
                        help="the CLI process (default: the nearest "
                        "ancestor that is no shell)")
    parser.add_argument("--watch-seconds", type=float, default=WATCH_SECONDS)
    args = parser.parse_args(argv)
    # Who the session is comes first: no file is made and nothing printed
    # for a session that is no named coordinator.
    try:
        payload = json.load(stdin)
    except ValueError:
        return 0
    if not isinstance(payload, dict):
        return 0
    state = coordinator_state(os.path.expanduser(args.state_dir),
                              args.efforts, payload.get("session_id"))
    if state is None:
        return 0
    cli = process_identity(args.cli_pid or cli_process())
    if cli is None:
        return 0
    try:
        if args.event == "watch":
            return watch(state, cli, args.watch_seconds, stderr)
        if args.event == "end":
            end(state, cli)
            return 0
        text = read_live(state, cli, args.event == "prompt" or
                         not payload.get("stop_hook_active"))
    except OSError as error:
        print("tell: the inbox of %s was not read: %s" % (state, error),
              file=stderr)
        return 0
    if text is None:
        return 0
    if args.event == "prompt":
        output = {"hookSpecificOutput": {
            "hookEventName": "UserPromptSubmit", "additionalContext": text}}
    else:
        output = {"decision": "block", "reason": text}
    json.dump(output, stdout)
    return 0


def reach(state):
    """How the live session of `state` reads a message just queued: "woken"
    while its watcher waits, "turn" when the watcher fired for a CLI that
    lives (its turn's Stop hook reads the inbox), else None: nothing wakes
    it."""
    try:
        fd = os.open(state + WATCH_LOCK, os.O_RDWR | os.O_CREAT, 0o600)
    except OSError:
        return None
    try:
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except BlockingIOError:
        return "woken"
    finally:
        os.close(fd)
    cli = read_json(state + WATCH_FIRED).get("cli")
    if isinstance(cli, list) and len(cli) == 2 and isinstance(cli[0], int) \
            and process_identity(cli[0]) == cli:
        return "turn"
    return None


def interactive(state):
    """Whether the session file marks a live session of russ's
    (`"mode": "interactive"`), whose hooks read its inbox. A file that
    cannot be read is not marked here."""
    try:
        with open(state, encoding="utf-8") as f:
            return json.load(f).get("mode") == "interactive"
    except (OSError, ValueError, AttributeError):
        return False


def main(argv, stdout=sys.stdout, stderr=sys.stderr, environ=None,
         popen=subprocess.Popen, stdin=sys.stdin):
    if argv[:1] == ["--hook"]:
        return hook(argv[1:], stdout, stderr, stdin)
    environ = os.environ if environ is None else environ
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("name")
    parser.add_argument("message", nargs="?", help="required but for Main, "
                        "where none is a sweep")
    parser.add_argument(
        "--deciding", action="store_true",
        help="the message orders a land, is a verdict or grants a gate: its "
        "turn asks admission as a deciding job (F531)")
    parser.add_argument(
        "--outage", metavar="ROW",
        help="the message's work fixes the outage of follow-up row ROW (an "
        "F-number): its turn and runs are exempt from the quota burn "
        "controls while ROW is open on main's tip and its trigger starts "
        "with OUTAGE (F998)")
    parser.add_argument(
        "--outage-scope", choices=admission_policy.OUTAGE_SCOPES,
        default=None,
        help="with --outage: row (the default) exempts only the runs "
        "launched for ROW; coordinator exempts every run of the turn, "
        "whatever row it works on")
    parser.add_argument(
        "--from", dest="sender", metavar="NAME",
        help="the sender's name in a message to Main, for a caller that is "
        "no foreman (the deferred sweep); default: the foreman of "
        "DCFS_DISPATCHER_STATE")
    parser.add_argument("--wake-cmd", default=None, help="the command that "
                        "drains Main's inbox, given --drain-fd FD --log LOG "
                        "(default: python3 -I wake_orchestrator.py, main's "
                        "copy)")
    parser.add_argument("--efforts", default=DEFAULT_EFFORTS)
    # Main's inbox and the wake log are here too (wake_orchestrator.py).
    parser.add_argument("--state-dir", default=DEFAULT_STATE_DIR)
    parser.add_argument("--session-cmd", default=None, help="the command "
                        "that queues (default: python3 -I foreman_session.py "
                        "beside this file)")
    args = parser.parse_args(argv)
    if args.outage_scope is not None and args.outage is None:
        parser.error("--outage-scope needs --outage")
    if args.outage is not None and not re.fullmatch(r"F[0-9]+", args.outage):
        print("tell: --outage names a follow-up row such as F123, not %r: "
              "not sent" % args.outage, file=stderr)
        return 2
    if args.name.strip().lower() == MAIN:
        return tell_main(args, environ, stderr, popen)
    if args.message is None:
        parser.print_usage(stderr)
        print("tell: a message is required for a foreman", file=stderr)
        return 2
    try:
        with open(args.efforts, encoding="utf-8") as f:
            table = foremen(f.read())
    except OSError as error:
        print("tell: cannot read %s (%s), which is no answer: not sent"
              % (args.efforts, error), file=stderr)
        return 2
    wanted = args.name.strip().lower()
    number = table.get(wanted)
    if number is None:
        old = re.fullmatch(r"foreman-(\d+)", wanted)
        if old and int(old.group(1)) in table.values():
            number = int(old.group(1))
    if number is None:
        print("tell: no foreman named %r; valid: %s"
              % (args.name, ", ".join(
                  "%s (foreman-%d)" % (n.capitalize(), v)
                  for n, v in table.items())), file=stderr)
        return 2
    state = os.path.join(os.path.expanduser(args.state_dir),
                         "foreman-%d.session.json" % number)
    cmd = (shlex.split(args.session_cmd) if args.session_cmd else [
        sys.executable, "-I", os.path.join(
            os.path.dirname(os.path.abspath(__file__)),
            "foreman_session.py")])
    flags = ["--deciding"] if args.deciding else []
    if args.outage is not None:
        claim = {"owner": "outage:" + args.outage, "priority": 1,
                 "outage": args.outage}
        if args.outage_scope is not None:
            claim["scope"] = args.outage_scope
        flags += ["--work-claims", json.dumps([claim])]
    status = subprocess.run(
        cmd + [*flags, state, "--", args.message]).returncode
    if status or not interactive(state):
        return status
    how = reach(state)
    if how == "woken":
        print("tell: queued for %s; its live session is woken to read it"
              % args.name, file=stdout)
    elif how == "turn":
        print("tell: queued for %s; its live session reads it when its "
              "current turn ends" % args.name, file=stdout)
    else:
        print("tell: queued for %s, but no reader of its live session runs "
              "(it is closed, idle past its watcher, or its hooks are not "
              "installed): nothing reads the message until one does, or "
              "until a drainer does once the session is headless; if it "
              "cannot wait, say so in your turn text" % args.name,
              file=stderr)
        return 4
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
