# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The clang-tidy check inventory against the pinned clang-tidy.

The inventory is the table of docs/plan/notes/clang-tidy-inventory-*.md: one
row per check, `| `check` | state | reason |`, where the state is one of

- `enabled`: .clang-tidy names the check itself,
- `enabled by glob`: only a wildcard of .clang-tidy's Checks turns it on,
- `to enable, N findings`: appropriate for dcfs, off until N findings are
  fixed,
- `off`: not appropriate for dcfs; the reason column says why.

`problems` compares the table with the checks the binary lists
(`clang-tidy --list-checks -checks='*'`) and with the checks .clang-tidy
enables (`--list-checks` under its config).
"""

import re

STATES = ("enabled", "enabled by glob", "to enable", "off")
_NAME = r"[a-z][a-z0-9]*-[A-Za-z0-9.-]+"
_ROW = re.compile(r"^\|\s*`([^`]+)`\s*\|([^|]*)\|([^|]*)\|\s*$")
_TO_ENABLE = re.compile(r"to enable, (\d+) findings?")


def parse_checks(listing):
    """The check names of `clang-tidy --list-checks` output."""
    return [line.strip() for line in listing.splitlines()
            if re.fullmatch(r"\s+" + _NAME, line)]


def parse_table(text):
    """[(check, state, reason)] of the table rows, in order. The state of
    `to enable, N findings` is kept whole."""
    return [(m.group(1), m.group(2).strip(), m.group(3).strip())
            for m in map(_ROW.match, text.splitlines()) if m]


def explicit_checks(config_text):
    """The check names .clang-tidy's Checks enables by their own name."""
    match = re.search(r"^Checks:\s*(?:>-?\s*)?'?(.*?)'?\s*^\w", config_text,
                      re.MULTILINE | re.DOTALL)
    if not match:
        raise ValueError(".clang-tidy has no Checks")
    return {entry for entry in re.split(r"[,\s]+", match.group(1))
            if re.fullmatch(_NAME, entry)}


def state_kind(state):
    """The state without its count, or None for an unknown state."""
    if _TO_ENABLE.fullmatch(state):
        return "to enable"
    return state if state in STATES else None


def problems(checks, table_text, enabled, explicit):
    """The disagreements between the table and the binary and config."""
    rows = parse_table(table_text)
    found = []
    seen = set()
    for check, state, reason in rows:
        if check in seen:
            found.append("%s has more than one row" % check)
        seen.add(check)
        if check not in checks:
            found.append("%s is in the table but the pinned clang-tidy "
                         "lists no such check" % check)
            continue
        kind = state_kind(state)
        if kind is None:
            found.append("%s has the state '%s', which is none of: %s "
                         "(or 'to enable, N findings')"
                         % (check, state, ", ".join(STATES)))
        elif kind == "off" and not reason:
            found.append("%s is off with no reason" % check)
        elif kind == "enabled" and (check not in enabled
                                    or check not in explicit):
            found.append("%s is marked enabled but .clang-tidy %s" % (
                check, "does not enable it" if check not in enabled
                else "does not name it"))
        elif kind == "enabled by glob" and (check not in enabled
                                            or check in explicit):
            found.append("%s is marked enabled by glob but %s" % (
                check, "it is not enabled" if check not in enabled
                else ".clang-tidy names it"))
        elif kind in ("off", "to enable") and check in enabled:
            found.append("%s is marked %s but .clang-tidy enables it"
                         % (check, kind))
    for check in checks:
        if check not in seen:
            found.append("%s is a check of the pinned clang-tidy with no "
                         "row in the table" % check)
    return found
