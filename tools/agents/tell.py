# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Queues a message in another foreman's inbox, by name (F522).

    tell.py NAME MESSAGE
    tell.py Main [MESSAGE]

NAME is a foreman's name from the table of docs/plan/efforts/README.md
(Hopper, Lamport, ...), or its `foreman-N`. Every coordinator in the table is
reached the same way, through its inbox, headless or interactive: tell picks
the transport (Main's instruction in row F1299, answering russ's question of
2026-12-01, "Shouldn't messaging be using the inbox anyway?"). A coordinator
marked interactive (`"mode": "interactive"` in its session file, set by hand)
is a live Claude Code session of russ's; no drainer reads its inbox, its hooks
do (`tell.py --hook`, below), and tell says who reads the message:
  queued; ... woken to read it      exit 0: its watcher holds STATE.watch
  queued; ... when its turn ends    exit 0: its watcher fired for a CLI that
                                    lives, whose Stop hook reads the inbox
  queued, but no reader ... runs    exit 4: the session is closed, idle
                                    past its watcher, or not restarted
                                    since the hooks were added; nothing
                                    reads the message until one does, or
                                    until a drainer does once the session
                                    is headless. Until every interactive
                                    coordinator session has restarted, a
                                    message that cannot wait goes by
                                    SendMessage to that session
                                    (docs/rules/process/escalate-to-main.md)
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

The hooks of .claude/settings.json
(docs/plan/notes/live-reader-hooks-2026-12-01.md), which every Claude Code
session in the repository runs, an interactive session only once restarted:
the reader of an interactive coordinator's inbox
(formal/foreman_inbox_live.tla). Each reads the hook's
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
at SessionStart, UserPromptSubmit and Stop) holds a lock on STATE.watch
(tell only tests it), waits on the inbox (inotify) and on the CLI's exit (a
pidfd) and, when a message is queued that no batch holds, exits 2, which wakes
an idle CLI; its turn's Stop hook then gives the message. Any error exits 0,
named on stderr. `end` (SessionEnd: /clear, /resume, exit) ends the
watcher of the same CLI, which a CLI that lives on would not end.
"""

import argparse
import contextlib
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


# The live reader's files beside STATE: the batch the last reader hook gave
# and the CLI process it gave it to; the watcher's lock; and the CLI its last
# wake was for.
HOOK_RECORD = ".hook"
WATCH_LOCK = ".watch"
WATCH_FIRED = ".watch.fired"
# The running watcher, {cli, nonce}, and the end hook's word to it, {nonce}.
WATCH_OWNER = ".watch.owner"
WATCH_END = ".watch.end"
# The watcher hook's timeout in .claude/settings.json: 14 days, under the
# 2^31 - 1 ms (24.8 days) a JavaScript timer holds (MDN, setTimeout(),
# "Maximum delay value"). The CLI enforces it on an asyncRewake hook (the
# hooks reference, "Run hooks in the background").
WATCH_TIMEOUT = 14 * 24 * 3600
# The watcher leaves a minute before that timeout: a timer, which
# docs/rules/style/no-timers.md permits only where the thing waited for
# cannot signal. The CLI's kill at the hook timeout cannot (the hooks
# reference names no event for it), and a killed watcher leaves its owner
# record behind. Every other end is an event the watcher waits on: its CLI's
# exit (a pidfd), the end hook's record and a message (inotify). So only a
# watcher whose CLI neither exits nor ends its session, with no message,
# reaches this deadline, and it, not the CLI's kill, ends the watch.
WATCH_SECONDS = WATCH_TIMEOUT - 60
# The processes between the CLI and its hook: the hooks reference runs a
# command hook through a shell.
SHELLS = frozenset(("sh", "bash", "dash", "zsh"))
# The watcher's lock on STATE.watch is an open file description lock (man 2
# fcntl, "Open file description locks (non-POSIX)"). Unlike flock(2), it can
# be tested without being taken: F_OFD_GETLK reports a conflicting lock and
# takes none, so tell's look never makes a starting watcher think another
# runs. The hermetic Python's fcntl module lacks the two commands; their
# values are include/uapi/asm-generic/fcntl.h's (Linux v7.3-rc7).
F_OFD_GETLK = 36
F_OFD_SETLK = 37
# struct flock (man 2 fcntl), x86-64: l_type and l_whence (short), l_start
# and l_len (off_t, l_len 0 is the whole file), l_pid (0 for an OFD lock).
FLOCK = struct.Struct("hhqqi4x")
WHOLE_FILE = FLOCK.pack(fcntl.F_WRLCK, os.SEEK_SET, 0, 0, 0)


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


def batch_text(paths, state, names, repeated):
    """One block per message, as a drainer's turn prompt has them
    (inbox.message_block)."""
    return "\n\n".join([
        "tell: the inbox of your coordinator session (%s) holds these "
        "messages, sent to you with tools/agents/tell.py; they count as read "
        "once you have them, so act on them as on a turn's" % state] + [
            inbox.message_block(int(name), name in repeated,
                                inbox.read_message(paths, name))
            for name in names])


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
        mark = inbox.read_mark(state + ".mark") - confirm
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


def lock_watch(fd):
    """Takes the watcher's lock on STATE.watch, open as `fd`, without
    waiting; BlockingIOError when another watcher holds it (man 2 fcntl,
    F_OFD_SETLK: "If a conflicting lock is held on the file, then return -1
    and set errno to EAGAIN"). The lock goes with the last descriptor of
    that open, at the latest when its process dies."""
    fcntl.fcntl(fd, F_OFD_SETLK, WHOLE_FILE)


def watch_held(fd):
    """Whether a watcher holds the lock on STATE.watch, open as `fd`. Takes
    no lock (man 2 fcntl, F_OFD_GETLK: when the lock could be placed,
    "fcntl() does not actually place it, but returns F_UNLCK in the l_type
    field")."""
    found = fcntl.fcntl(fd, F_OFD_GETLK, WHOLE_FILE)
    return FLOCK.unpack(found)[0] != fcntl.F_UNLCK


def add_watch(notify, path, mask):
    if inbox.LIBC.inotify_add_watch(notify, os.fsencode(path), mask) < 0:
        raise OSError(ctypes.get_errno(), "inotify_add_watch")


def unlink_if(path, key, value):
    """Removes `path` when its JSON names `value` under `key`."""
    if read_json(path).get(key) == value:
        try:
            os.unlink(path)
        except FileNotFoundError:
            pass


def watch_events(state):
    """An inotify descriptor watching the inbox for a message and STATE's
    directory for the end hook's record, which is renamed into place
    (inbox.write_durably)."""
    notify = inbox.LIBC.inotify_init1(inbox.IN_CLOEXEC)
    if notify < 0:
        raise OSError(ctypes.get_errno(), "inotify_init1")
    try:
        os.makedirs(inbox.Paths(state).inbox, exist_ok=True)
        add_watch(notify, inbox.Paths(state).inbox,
                  inbox.IN_CREATE | inbox.IN_MOVED_TO)
        add_watch(notify, os.path.dirname(state), inbox.IN_MOVED_TO)
    except OSError:
        os.close(notify)
        raise
    return notify


def wait_for_wake(state, cli, deadline, fds, nonce, stderr):
    """The watcher's loop: True once a message waits that no batch holds;
    False when the CLI exits (its pidfd is ready), the end hook names this
    watcher's `nonce`, or the deadline passes."""
    notify, pidfd = fds
    end_name = os.fsencode(os.path.basename(state + WATCH_END))
    while not wake(state, cli, stderr):
        left = deadline - time.monotonic()
        if left <= 0:
            return False
        ready = select.select([notify, pidfd], [], [], left)[0]
        if pidfd in ready:
            return False
        if notify not in ready:
            # The deadline passed: the next pass leaves.
            continue
        if end_name in inbox.event_names(
                os.read(notify, inbox.INOTIFY_READ_SIZE)) and \
                read_json(state + WATCH_END).get("nonce") == nonce:
            return False
    return True


def watch(state, cli, seconds, stderr):
    """The watcher hook: 2 once a message waits that no batch holds, else 0
    when the CLI exits, the end hook of its CLI runs (its session ended),
    another watcher runs, or `seconds` pass. It lets go of its lock
    before its last look, so that a sender that found the lock held has its
    message seen."""
    lock = os.open(state + WATCH_LOCK, os.O_RDWR | os.O_CREAT | os.O_CLOEXEC,
                   0o600)
    try:
        lock_watch(lock)
    except BlockingIOError:
        os.close(lock)
        return 0
    deadline = time.monotonic() + seconds
    # Names this watcher to the end hook: an end record of an earlier
    # watcher, of a session of this CLI that ended before it, has another.
    nonce = os.urandom(16).hex()
    fds = []
    try:
        fds.append(watch_events(state))
        # Bazel's hermetic Python has no os.pidfd_open: the raw syscall.
        try:
            fds.append(liveness_scan.syscall(liveness_scan.SYS_PIDFD_OPEN,
                                             cli[0], 0))
        except ProcessLookupError:
            return 0
        if process_identity(cli[0]) != cli:
            return 0
        inbox.write_durably(state + WATCH_OWNER,
                            json.dumps({"cli": cli, "nonce": nonce}))
        # The last wake was served: its turn's Stop hook ran, or this
        # watcher would not hold the lock.
        try:
            os.unlink(state + WATCH_FIRED)
        except FileNotFoundError:
            pass
        if wait_for_wake(state, cli, deadline, fds, nonce, stderr):
            return 2
    finally:
        for fd in fds:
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


def hook_arguments(argv, stderr):
    """tell.py --hook's arguments; argparse's SystemExit when they are bad,
    its message on `stderr`."""
    parser = argparse.ArgumentParser(prog="tell.py --hook")
    parser.add_argument("event", choices=("prompt", "stop", "watch", "end"))
    parser.add_argument("--state-dir", default=DEFAULT_STATE_DIR)
    parser.add_argument("--efforts", default=DEFAULT_EFFORTS)
    parser.add_argument("--cli-pid", type=int, default=None,
                        help="the CLI process (default: the nearest "
                        "ancestor that is no shell)")
    parser.add_argument("--watch-seconds", type=float, default=WATCH_SECONDS)
    with contextlib.redirect_stderr(stderr):
        return parser.parse_args(argv)


def hook(argv, stdout, stderr, stdin):
    """tell.py --hook EVENT: see the module docstring. Exits 0 but for the
    watcher's wake (2), whatever fails: a hook's other exits block or show
    an error in every session of the repository (hooks reference, "Exit
    code 2 behavior"), so an error is named on stderr and gives nothing."""
    try:
        return run_hook(hook_arguments(argv, stderr), stdout, stderr, stdin)
    except SystemExit:
        print("tell.py --hook: bad arguments %s: nothing read"
              % shlex.join(argv), file=stderr)
    except OSError as error:
        print("tell.py --hook: the inbox was not read: %s" % error,
              file=stderr)
    except Exception as error:  # noqa: BLE001 - any failure exits 0.
        print("tell.py --hook: %s: %s: nothing read"
              % (type(error).__name__, error), file=stderr)
    return 0


def run_hook(args, stdout, stderr, stdin):
    """The hook `args.event` for the session the hook input names; 0 at
    once for a session that is no named coordinator."""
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
    cli = state and process_identity(args.cli_pid or cli_process())
    if not cli:
        return 0
    if args.event == "watch":
        return watch(state, cli, args.watch_seconds, stderr)
    if args.event == "end":
        end(state, cli)
        return 0
    text = read_live(state, cli, args.event == "prompt" or
                     not payload.get("stop_hook_active"))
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
    it. The look takes no lock (watch_held), so a watcher that starts
    meanwhile still runs."""
    try:
        fd = os.open(state + WATCH_LOCK, os.O_RDWR | os.O_CREAT | os.O_CLOEXEC,
                     0o600)
    except OSError:
        return None
    try:
        if watch_held(fd):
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
              "(it is closed, idle past its watcher, or not restarted since "
              "the live reader's hooks were added to .claude/settings.json): "
              "nothing reads the message until one does, or until a drainer "
              "does once the session is headless. Until every interactive "
              "coordinator session has restarted "
              "(docs/plan/notes/live-reader-hooks-2026-12-01.md), a message "
              "that cannot wait goes by SendMessage to that live session "
              "(docs/rules/process/escalate-to-main.md)" % args.name,
              file=stderr)
        return 4
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
