# SPDX-License-Identifier: MIT
"""Queues a message in another foreman's inbox, by name (F522).

    tell.py NAME MESSAGE
    tell.py Main [MESSAGE]

NAME is a foreman's name from the table of docs/plan/efforts/README.md
(Hopper, Lamport, ...), or its `foreman-N`. A foreman marked interactive
(`"mode": "interactive"` in its session file, which is set by hand until
the interactive mode lands) is refused: a queued message would start a
headless turn beside its live session; use SendMessage. Brooks has a row
in the table and is matched; what refuses it is that check on
foreman-15.session.json.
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

# python3 -I leaves the script's directory off sys.path:
# https://docs.python.org/3/using/cmdline.html#cmdoption-I
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import admission_policy  # noqa: E402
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


def main(argv, stdout=sys.stdout, stderr=sys.stderr, environ=None,
         popen=subprocess.Popen):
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
        claim = {"owner": "outage:" + args.outage, "priority": 1,
                 "outage": args.outage}
        if args.outage_scope is not None:
            claim["scope"] = args.outage_scope
        flags += ["--work-claims", json.dumps([claim])]
    return subprocess.run(
        cmd + [*flags, state, "--", args.message]).returncode


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
