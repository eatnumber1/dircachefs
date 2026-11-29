#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""One reading of the usage meters, printed together.

    bazel run //tools/agents:quota_reading

Prints one line per pool, "POOL: N% used, resets TIME", for Claude's session
and weekly meters (claude_usage.py), agy's pools (`agy -p /usage`, which
process.md names as the one to use), the ChatGPT Plus windows
(codex_meter.py --json), the OpenCode Go windows (opencode_go.py, text
only: it has no --json flag) and the Cloudflare Workers AI daily neurons
(cloudflare_meter.py, one text line) and the MiniMax M Plan windows
(minimax_meter.py, two text lines) and the Ollama Pro month
(ollama_meter.py, one text line) and the Anthropic API credit
(console_balance.py, three text lines). A pool whose meter could not be read,
or whose panel has no row for it, prints "POOL: unreadable": a reading is
never guessed or carried over, and a panel that did not draw completely is
not 0%. A Go window that has not started prints "not started" instead of a
reset; an agy window the panel calls disabled (it has no limit) prints
"disabled". The reason for a failed meter is on stderr. Exit status 1 if any
pool is unreadable. It writes no dashboard file: dashboard_lanes.py `quota`
records readings, from the same readers.
"""

import os
import subprocess
import sys

# python3 -I leaves the script's directory off sys.path:
# https://docs.python.org/3/using/cmdline.html#cmdoption-I
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dashboard_lanes  # noqa: E402

PARSE_ERRORS = (ValueError, TypeError, KeyError, IndexError)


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
    """Returns (lines, complete): one line per pool, and whether all read.

    Only the meters a pool of pools.toml names run, and only their pools
    have lines (dashboard_lanes.configured_meters, F1234)."""
    runner = getattr(env, "runner", None) or subprocess.run
    meters = dashboard_lanes.configured_meters(env)

    def read(meter, reader):
        return (reader(env, runner)
                if dashboard_lanes.runs_meter(meters, meter) else None)
    rows = parse(
        lambda text: dashboard_lanes.parse_claude_usage(text, env),
        read("claude_usage", dashboard_lanes.read_claude_meter), env)
    agy_text = read("agy", dashboard_lanes.read_agy_meter)
    rows.update(parse(dashboard_lanes.parse_agy_usage, agy_text, env))
    disabled = (set(dashboard_lanes.parse_agy_disabled(agy_text))
                if agy_text else set())
    for meter, parser, reader in (
            ("codex", dashboard_lanes.parse_codex_usage,
             dashboard_lanes.read_codex_meter),
            ("opencode_go", dashboard_lanes.parse_go_usage,
             dashboard_lanes.read_go_meter),
            ("cloudflare", dashboard_lanes.parse_cloudflare_usage,
             dashboard_lanes.read_cloudflare_meter),
            ("minimax", dashboard_lanes.parse_minimax_usage,
             dashboard_lanes.read_minimax_meter),
            ("ollama", dashboard_lanes.parse_ollama_usage,
             dashboard_lanes.read_ollama_meter),
            ("console_balance", dashboard_lanes.parse_console_balance,
             dashboard_lanes.read_console_balance)):
        rows.update(parse(parser, read(meter, reader), env))
    pools = [pool for pool in dashboard_lanes.POOL_ORDER
             if dashboard_lanes.runs_meter(
                 meters, dashboard_lanes.ROW_METERS[pool])]
    lines = []
    for pool in pools:
        row = rows.get(pool)
        if row is None and pool in disabled:
            lines.append("%s: disabled" % pool)
        elif row is None:
            lines.append("%s: unreadable" % pool)
        elif row["resets"] is None:
            # %g: the new meters' percents are floats (12.3), the old ones
            # ints; %g prints both as the meters do, %d would truncate.
            lines.append("%s: %g%% used, not started"
                         % (pool, row["used_pct"]))
        else:
            lines.append("%s: %g%% used, resets %s"
                         % (pool, row["used_pct"], row["resets"]))
    complete = all(pool in rows or pool in disabled for pool in pools)
    return lines, complete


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
