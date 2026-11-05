# SPDX-License-Identifier: MIT
"""Queues a message in another foreman's inbox, by name (F522).

    tell.py NAME MESSAGE

NAME is a foreman's name from the table of docs/plan/efforts/README.md
(Hopper, Lamport, ...), or its old `foreman-N`. The message goes through
foreman_session.py to ~/.cache/dcfs/foreman-N.session.json, the way every
message between foremen travels (docs/rules/process/escalate-to-main.md);
Main does not relay them. A name the table does not list is refused and the
valid ones are listed. See README.md in this directory ("tell").
"""

import argparse
import os
import re
import shlex
import subprocess
import sys

ROW = re.compile(r"^\|[^|]*\|\s*([A-Za-z][A-Za-z-]*)\s*\(was foreman-(\d+)")
DEFAULT_EFFORTS = os.path.join(
    os.path.dirname(os.path.dirname(os.path.dirname(
        os.path.abspath(__file__)))), "docs", "plan", "efforts", "README.md")
DEFAULT_STATE_DIR = "~/.cache/dcfs"


def foremen(text):
    """{lower-case name: number} from the rows of the efforts table that name
    a foreman as `Name (was foreman-N ...)`."""
    found = {}
    for line in text.splitlines():
        match = ROW.match(line)
        if match:
            found[match.group(1).lower()] = int(match.group(2))
    return found


def main(argv, stdout=sys.stdout, stderr=sys.stderr):
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("name")
    parser.add_argument("message")
    parser.add_argument("--efforts", default=DEFAULT_EFFORTS)
    parser.add_argument("--state-dir", default=DEFAULT_STATE_DIR)
    parser.add_argument("--session-cmd", default=None, help="the command "
                        "that queues (default: python3 -I foreman_session.py "
                        "beside this file)")
    args = parser.parse_args(argv)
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
    return subprocess.run(cmd + [state, args.message]).returncode


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
