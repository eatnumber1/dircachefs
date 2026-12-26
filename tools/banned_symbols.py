# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Reads tools/banned_symbols.txt for tools/repo_shape.py.

The check of the shipped binary is tools/banned_symbols.cc, whose header
describes the lines of the list.
"""


class DenyListError(Exception):
    """The deny list is malformed."""


def parse_deny_list(text):
    """Returns (bans, allows): [(glob, rule)] and [(origin, glob, via,
    reason)], `via` None on a line without one."""
    bans = []
    allows = []
    for number, line in enumerate(text.splitlines(), 1):
        line = line.split("#", 1)[0].strip()
        if not line:
            continue
        head, bar, why = (part.strip() for part in line.partition("|"))
        words = head.split()
        if not bar or not why:
            raise DenyListError("line %d: no '| rule' or reason" % number)
        if words and words[0] == "input":
            continue
        if len(words) == 2 and words[0] == "ban":
            bans.append((words[1], why))
        elif len(words) == 3 and words[0] == "allow":
            allows.append((words[1], words[2], None, why))
        elif len(words) == 5 and words[0] == "allow" and words[3] == "via":
            allows.append((words[1], words[2], words[4], why))
        else:
            raise DenyListError("line %d: not 'ban GLOB', 'allow ORIGIN GLOB' "
                                "or 'allow ORIGIN GLOB via FUNCTION': %r"
                                % (number, head))
    return bans, allows


PASS_THROUGH = "pass-through to a child's exec (russ, 2026-12-22)"
