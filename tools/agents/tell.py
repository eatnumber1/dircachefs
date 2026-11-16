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
The message goes through foreman_session.py to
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


def main(argv, stdout=sys.stdout, stderr=sys.stderr):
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
