# SPDX-License-Identifier: MIT
"""The class of a coordinator (config/priority_classes.toml): 1, 2 or 3.

A class has a share of a pool's pace budget (SHARES), and admission.py skips
the burn check of a deciding job only for class 1 (Main, 2026-11-09, msgs 223
and 260). The sweeps of deferred coordinators and launches go by class too.
The table is keyed by the efforts roster's names, lower-cased; a name in no
list is class 3. The functions here take plain values and read only the table
and the roster they are given.

Strict order, no aging (Main, 2026-11-10, in writing): the sweeps serve a
lower class number first, however long a higher one has waited. Aging is a
timer (docs/rules/style/no-timers.md), and class 3 is coordination, which
earns its place only by unblocking class 1. What unblocks class 1 inherits
class 1 (priority inheritance, Sha, Rajkumar and Lehoczky, 1990): a deciding
message takes the class of the coordinator that sent it (sender_of), and the
turn it causes and the launches that turn starts run as that coordinator
(DCFS_COORDINATOR). So a class 3 launch that class 1 saturates the pool
against is one class 1 does not need. The shares stay as designed. The sender
is the name the message says it is from: the inbox has no authenticated
sender, so the inheritance trusts the text, as is_deciding does."""

import os
import re
import sys
import tomllib

# python3 -I does not put the script's directory on sys.path.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import tell  # noqa: E402

DEFAULT_CLASSES = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                               "config", "priority_classes.toml")
# The share of a pool's budget a class of coordinator may burn.
SHARES = {1: 1.0, 2: 0.75, 3: 0.5}
UNKNOWN_CLASS = 3


def class_of(name, table):
    """The class of coordinator `name` in `table` (read_classes): 3 for a
    name in no list."""
    return table.get(name.lower(), UNKNOWN_CLASS)


# "[deciding] Gray (durability): GATE ..." or "Gray: ...": the sender's name.
SENDER = re.compile(r"^(?:\[deciding\]\s*)?([A-Za-z][A-Za-z-]*)"
                    r"(?: \([^)]*\))?:")


def sender_of(text):
    """The lower-case name `text` says it is from, or None."""
    match = SENDER.match(text.lstrip())
    return match.group(1).lower() if match else None


def read_classes(path):
    """{lower-case name: class} from the class1, class2 and class3 lists of
    the TOML file at `path`. A file that cannot be read or a list that is not
    names raises OSError or ValueError."""
    table = {}
    with open(path, "rb") as f:
        data = tomllib.load(f)
    for cls in SHARES:
        names = data.get("class%d" % cls, [])
        if not (isinstance(names, list)
                and all(isinstance(n, str) for n in names)):
            raise ValueError("class%d is not a list of names" % cls)
        for name in names:
            table[name.lower()] = cls
    return table


def state_class(state_path, classes=None, efforts=None):
    """The class of the coordinator whose session file is `state_path`
    (foreman-N.session.json): 3 where the roster does not name it or the
    table cannot be read, since this only orders work and the strictest
    class is the safe one."""
    name = tell.coordinator_name(state_path, efforts)
    try:
        return class_of(name or "", read_classes(classes or DEFAULT_CLASSES))
    except (OSError, ValueError):
        return UNKNOWN_CLASS
