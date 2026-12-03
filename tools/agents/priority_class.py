# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Fallback ranks from config/priority_classes.toml: 1, 2 or 3.

Main 370/379: classes are temporary priority inputs, never budget shares.
Explicit work priority and inherited dependency claims take precedence.
The sweeps of deferred coordinators and launches go by class too.
The table is keyed by the efforts roster's names, lower-cased; a name in no
list is class 3. The functions here take plain values and read only the table
and the roster they are given.

There is no aging promotion. The queue records the sending session's
execution identity, not a name asserted in message text. A blocking turn and
its launches can use that inherited coordinator as a fallback, while explicit
work claims carry priority and expiring-pool opportunities through further
prerequisites. F948 replaces coordinator-name ranks with work-derived ranks;
the class lists themselves are deliberately retained in this slice."""

import os
import sys
import tomllib

# python3 -I does not put the script's directory on sys.path.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import tell  # noqa: E402

DEFAULT_CLASSES = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                               "config", "priority_classes.toml")
CLASSES = (1, 2, 3)
UNKNOWN_CLASS = 3


def class_of(name, table):
    """The class of coordinator `name` in `table` (read_classes): 3 for a
    name in no list."""
    return table.get(name.lower(), UNKNOWN_CLASS)


def read_classes(path):
    """{lower-case name: class} from the class1, class2 and class3 lists of
    the TOML file at `path`. A file that cannot be read or a list that is not
    names raises OSError or ValueError."""
    table = {}
    with open(path, "rb") as f:
        data = tomllib.load(f)
    for cls in CLASSES:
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
