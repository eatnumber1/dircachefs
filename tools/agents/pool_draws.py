# SPDX-License-Identifier: MIT
"""Which step drew how many tokens from which pool, and when.

Reads the foreman runs' tokens.json (~/.cache/dcfs/foreman-runs/*/) and
prints one JSON record per line for each pool a run drew from in the last
HOURS hours:

    {"pool", "run", "step", "start", "end", "tokens"}

`end` is the time tokens.json was written; `start` is the time usage.before
was written, or `end` less the sessions' durations where the run has none.
`step` is the plan step the run's name starts with, null for a run that
names none. Tokens are the ledger's count (cost_data.tokens_of_session). A
free or local model draws no pool and is left out; a tokens.json that
cannot be read is a note on stderr.
"""

import argparse
import datetime
import json
import os
import sys

# python3 -I does not put the script's directory on sys.path.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cost_data  # noqa: E402
import dashboard_base as base  # noqa: E402

DEFAULT_RUNS = "~/.cache/dcfs/foreman-runs"
STAMP = "%Y-%m-%dT%H:%M:%SZ"


def agent_of(session):
    """The backend agent column of a session, as cost_data.pool_label wants
    it: a session with a list price is a claude one."""
    if "cost_usd" in session:
        return cost_data.CLAUDE_AGENT
    return "opencode" if "/" in session["model"] else "agy"


def stamp(seconds):
    return datetime.datetime.fromtimestamp(
        seconds, datetime.timezone.utc).strftime(STAMP)


def draws(runs, now, hours, notes=None):
    """The draws of the runs in `runs` that ended in the last `hours` hours
    before `now`: a list of {pool, run, step, start, end, tokens}."""
    notes = [] if notes is None else notes
    since = now.timestamp() - hours * 3600
    found = []
    for name in sorted(os.listdir(runs)):
        path = os.path.join(runs, name, "tokens.json")
        if not os.path.isfile(path):
            continue
        end = os.path.getmtime(path)
        if end < since:
            continue
        try:
            with open(path, encoding="utf-8") as f:
                sessions = json.load(f)["sessions"]
        except (OSError, ValueError, KeyError) as e:
            notes.append("%s: %s" % (path, type(e).__name__))
            continue
        before = os.path.join(runs, name, "usage.before")
        if os.path.isfile(before):
            start = os.path.getmtime(before)
        else:
            start = end - sum(s.get("duration_s") or 0 for s in sessions)
        pools = {}
        for session in sessions:
            pool = cost_data.pool_label(agent_of(session), session["model"])
            if pool == cost_data.UNPOOLED:
                continue
            total = cost_data.tokens_of_session(session)["total"]
            if total is None:
                notes.append("%s: a %s session reports no token count"
                             % (path, session["model"]))
                continue
            pools[pool] = pools.get(pool, 0) + total
        for pool, tokens in sorted(pools.items()):
            found.append({"pool": pool, "run": name,
                          "step": base.base_step(name), "start": stamp(start),
                          "end": stamp(end), "tokens": tokens})
    return found


def main(argv, stdout=sys.stdout, stderr=sys.stderr, now=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--runs", default=DEFAULT_RUNS)
    parser.add_argument("--hours", type=float, default=6.0)
    args = parser.parse_args(argv)
    now = now or datetime.datetime.now(datetime.timezone.utc)
    notes = []
    for record in draws(os.path.expanduser(args.runs), now, args.hours,
                        notes):
        stdout.write(json.dumps(record, sort_keys=True) + "\n")
    for note in notes:
        stderr.write("pool_draws: %s\n" % note)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
