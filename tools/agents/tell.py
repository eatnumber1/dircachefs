# SPDX-License-Identifier: MIT
"""Queues a message in another foreman's inbox, by name (F522).

    tell.py NAME MESSAGE

NAME is a foreman's name from the table of docs/plan/efforts/README.md
(Hopper, Lamport, ...), or its `foreman-N`. A foreman marked interactive
(`"mode": "interactive"` in its session file, which is set by hand until
the interactive mode lands) is refused: a queued message would start a
headless turn beside its live session; use SendMessage. Brooks has a row
in the table and is matched; what refuses it is that check on
foreman-15.session.json.
NAME "Main" (any case) is Main's session, not a foreman: the message goes
through wake_orchestrator.py's switch route, with DCFS_DISPATCHER and
DCFS_DISPATCHER_STATE taken out of the environment (a foreman's turn has them
set to its own session, which the wake would then resume), prefixed
"<Sender> (foreman-N) to Main: " (F972). If it cannot be delivered and the wake
has kept it (exit status 4), it goes out with the next message to Main; tell
exits non-zero either way and says "kept" only for that status, so any other
failure means the message must be said in the turn text.
Otherwise the message goes through foreman_session.py to
~/.cache/dcfs/foreman-N.session.json, the way every message between
foremen travels (docs/rules/process/escalate-to-main.md); Main does not
relay them. A name the table does not list is refused and the
valid ones are listed. See README.md in this directory ("tell").
"""

import argparse
import json
import os
import re
import shlex
import subprocess
import sys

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


def coordinator_name(state_path, efforts=None):
    """The lower-case name the efforts roster gives the coordinator whose
    session file is `state_path` (foreman-N.session.json), or None: a file
    with no foreman number, a roster that cannot be read or one with no row
    for N."""
    match = re.match(r"foreman-(\d+)\.", os.path.basename(state_path))
    if not match:
        return None
    try:
        with open(efforts or DEFAULT_EFFORTS, encoding="utf-8") as f:
            names = foremen(f.read())
    except (OSError, ValueError, AttributeError, TypeError):
        return None
    return next((name for name, number in names.items()
                 if number == int(match.group(1))), None)


MAIN = "main"
# The exit status of wake_orchestrator.py for a failed message it has kept on
# disk. Any other non-zero status says nothing about the message.
WAKE_KEPT_EXIT = 4
# How long a caller waits for a wake before it goes on without the answer:
# the deferred sweep for tell.py and a notify command, and the wake for its
# claude-code send. That send was measured: three wakes by a headless
# `claude -p --model haiku` took 10.6 to 11.5 s on 2026-10-24
# (dashboard.WAKE_TIMEOUT), and 90 s is 7.8 times the slowest. It is below
# the dashboard's 300 s because the sweep has other records to try. No
# measurement backs it for a wake on another route (F1055).
WAKE_TIMEOUT = 90
# The variables that name the calling foreman's own session.
FOREMAN_ENV = ("DCFS_DISPATCHER", "DCFS_DISPATCHER_STATE")


def sender_label(environ, efforts=None):
    """`Erlang (foreman-20)`: the foreman whose session file
    DCFS_DISPATCHER_STATE names, through the efforts roster; "unknown" when
    the variable is unset, names no foreman-N file or the roster has no row
    for N."""
    state = environ.get("DCFS_DISPATCHER_STATE")
    name = coordinator_name(state, efforts) if state else None
    if not name:
        return UNKNOWN_COORDINATOR
    number = re.match(r"foreman-(\d+)\.", os.path.basename(state)).group(1)
    return "%s (foreman-%s)" % (name.capitalize(), number)


def tell_main(args, environ, stderr):
    """Sends args.message to Main's session through wake_orchestrator.py's
    switch route; returns its exit status."""
    sender = args.sender or sender_label(environ, args.efforts)
    cmd = (shlex.split(args.wake_cmd) if args.wake_cmd else [
        sys.executable, "-I", os.path.join(
            os.path.dirname(os.path.abspath(__file__)),
            "wake_orchestrator.py")])
    code = subprocess.run(
        cmd + ["%s to Main: %s" % (sender, args.message)],
        env={k: v for k, v in environ.items() if k not in FOREMAN_ENV}
    ).returncode
    if code == WAKE_KEPT_EXIT:
        print("tell: Main's inbox did not take the message (exit %d); it was "
              "kept and goes out with the next message to Main: say it in "
              "your turn text too" % code, file=stderr)
    elif code:
        print("tell: Main's inbox did not take the message (exit %d); it may "
              "not have been kept: say it in your turn text" % code,
              file=stderr)
    return code


def interactive(state):
    """Whether the session file marks a live session of russ's
    (`"mode": "interactive"`): a message queued for it
    would start a headless turn beside the live one. A file that cannot be
    read is not marked here; the foreman_session.py the message goes
    through answers for it."""
    try:
        with open(state, encoding="utf-8") as f:
            return json.load(f).get("mode") == "interactive"
    except (OSError, ValueError, AttributeError):
        return False


def main(argv, stdout=sys.stdout, stderr=sys.stderr, environ=None):
    environ = os.environ if environ is None else environ
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("name")
    parser.add_argument("message")
    parser.add_argument(
        "--deciding", action="store_true",
        help="the message orders a land, is a verdict or grants a gate: its "
        "turn asks admission as a deciding job (F531)")
    parser.add_argument(
        "--outage", metavar="ROW",
        help="the message's work fixes the outage of open follow-up row ROW "
        "(an F-number): its turn and runs are exempt from the quota burn "
        "controls while the row is open (F998)")
    parser.add_argument(
        "--from", dest="sender", metavar="NAME",
        help="the sender's name in a message to Main, for a caller that is "
        "no foreman (the deferred sweep); default: the foreman of "
        "DCFS_DISPATCHER_STATE")
    parser.add_argument("--wake-cmd", default=None, help="the command that "
                        "wakes Main, for a route other than the default "
                        "(default: python3 -I wake_orchestrator.py beside "
                        "this file)")
    parser.add_argument("--efforts", default=DEFAULT_EFFORTS)
    parser.add_argument("--state-dir", default=DEFAULT_STATE_DIR)
    parser.add_argument("--session-cmd", default=None, help="the command "
                        "that queues (default: python3 -I foreman_session.py "
                        "beside this file)")
    args = parser.parse_args(argv)
    if args.outage is not None and not re.fullmatch(r"F[0-9]+", args.outage):
        print("tell: --outage names a follow-up row such as F123, not %r: "
              "not sent" % args.outage, file=stderr)
        return 2
    if args.name.strip().lower() == MAIN:
        return tell_main(args, environ, stderr)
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
    if interactive(state):
        print("tell: %s is in interactive mode, a live session: not queued; "
              "reach it with SendMessage to its session" % args.name,
              file=stderr)
        return 2
    cmd = (shlex.split(args.session_cmd) if args.session_cmd else [
        sys.executable, "-I", os.path.join(
            os.path.dirname(os.path.abspath(__file__)),
            "foreman_session.py")])
    flags = ["--deciding"] if args.deciding else []
    if args.outage is not None:
        flags += ["--work-claims", json.dumps(
            [{"owner": "outage:" + args.outage, "priority": 1,
              "outage": args.outage}])]
    return subprocess.run(
        cmd + [*flags, state, "--", args.message]).returncode


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
