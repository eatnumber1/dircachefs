# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Reads tools/approved_macros.txt for tools/style_checks.py.

The check of the list is tools/approved_macros.cc.
"""

import re

KINDS = ("prefixed", "exempt", "third_party")
IDENTIFIER = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")


def parse(text):
    """[(name, kind, date, allowance, grant)] of the list; ValueError."""
    entries, seen = [], set()
    for number, line in enumerate(text.splitlines(), 1):
        if not line.strip() or line.startswith("#"):
            continue
        parts = line.split("|", 4)
        if len(parts) != 5:
            raise ValueError("line %d: want name|kind|date|allowance|grant"
                             % number)
        name, prefix, date, allowance, grant = parts
        if not IDENTIFIER.match(name):
            raise ValueError("line %d: %r is not an identifier"
                             % (number, name))
        if prefix not in KINDS:
            raise ValueError("line %d: kind is one of %s"
                             % (number, ", ".join(KINDS)))
        if prefix == "prefixed" and not name.startswith("DCFS_"):
            raise ValueError("line %d: %s is marked prefixed but does not "
                             "start with DCFS_" % (number, name))
        if not re.fullmatch(r"\d{4}-\d\d-\d\d", date) or not grant.strip():
            raise ValueError("line %d: want a date and russ's words" % number)
        if name in seen:
            raise ValueError("line %d: %s is listed twice" % (number, name))
        seen.add(name)
        entries.append((name, prefix, date, allowance, grant))
    return entries


def stale_allowances(entries, reported):
    """Problems for the allowances whose macro `reported` (the names
    cppcoreguidelines-macro-usage reports, allowed or not) lacks."""
    return ["tools/approved_macros.txt: the allowance of %s is stale: "
            "cppcoreguidelines-macro-usage no longer reports it (converted, "
            "or its body gained # or ##); drop the allowance field, then run "
            "`bazel run //tools:approved_macros -- --write` "
            "(docs/style.md rule-macros-discouraged)" % e[0]
            for e in entries if e[3] and e[0] not in reported]
