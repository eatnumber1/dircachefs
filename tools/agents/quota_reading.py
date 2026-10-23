#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""One reading of Claude's and agy's usage meters, printed together.

    bazel run //tools/agents:quota_reading

Prints one line per pool, "POOL: N% used, resets TIME", for Claude's session
and weekly meters (claude_usage.py) and agy's pools (`agy -p /usage`, which
process.md names as the one to use). A pool whose meter could not be read, or
whose panel has no row for it, prints "POOL: unreadable": a reading is never
guessed or carried over, and a panel that did not draw completely is not 0%.
The reason for a failed meter is on stderr. Exit status 1 if any pool is
unreadable. It writes no dashboard file: dashboard_lanes.py `quota` records
readings, from the same readers.
"""

import os
import subprocess
import sys

import dashboard_lanes

PARSE_ERRORS = (ValueError, KeyError, IndexError)


def parse(parser, text, env):
    """The pool rows in a meter's text, {} if there is none or it is bad."""
    if text is None:
        return {}
    try:
        return {row["pool"]: row for row in parser(text)}
    except PARSE_ERRORS as e:
        env.stderr.write("quota_reading: unparseable meter: %r\n" % e)
        return {}


def read_quota(env):
    """Returns (lines, complete): one line per pool, and whether all read."""
    runner = getattr(env, "runner", None) or subprocess.run
    rows = parse(
        lambda text: dashboard_lanes.parse_claude_usage(text, env),
        dashboard_lanes.read_claude_meter(env, runner), env)
    rows.update(parse(
        dashboard_lanes.parse_agy_usage,
        dashboard_lanes.read_agy_meter(env, runner), env))
    lines = []
    for pool in dashboard_lanes.POOL_ORDER:
        row = rows.get(pool)
        lines.append("%s: unreadable" % pool if row is None else
                     "%s: %d%% used, resets %s"
                     % (pool, row["used_pct"], row["resets"]))
    return lines, all(pool in rows for pool in dashboard_lanes.POOL_ORDER)


def main(argv, env=None, stdout=sys.stdout):
    if argv:
        sys.stderr.write("usage: quota_reading (no arguments)\n")
        return 2
    env = env or dashboard_lanes.Env.from_environ(os.environ)
    lines, complete = read_quota(env)
    stdout.write("".join(line + "\n" for line in lines))
    return 0 if complete else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
