# SPDX-License-Identifier: MIT
"""Which step drew how many tokens from which pool, and when (F615).

Reads the foreman runs' tokens.json (~/.cache/dcfs/foreman-runs/*/) and
prints one JSON record per line for each pool a run drew from in the last
HOURS hours:

    {"pool", "run", "step", "start", "end", "tokens", "coordinator"}

`coordinator` is present only when the run's tokens.json names one (foreman
records the coordinator that launched the run, lower-cased).

`end` is the time tokens.json was written; `start` is the time usage.before
was written, or `end` less the sessions' durations where the run has none
(an upper bound on the span: the sessions may have run at once).
`step` is the plan step the run's name starts with, null for a run that
names none. Tokens are the ledger's count (cost_data.tokens_of_session). A
session's backend is the one foreman recorded; with none recorded it is claude
if the session has a cost_usd, else agy (foreman.session_backend). The
pool follows quota_share.pool_of. A free or local model draws no pool and
is left out. A run still going has no tokens.json and is not seen; a
tokens.json that cannot be read, or is not of the shape foreman writes, is
dropped whole with a note on stderr, and so is a missing runs directory.

`pool_draws effort-report ARGS...` runs the effort report (F736) with ARGS
and returns its code: who drew the pools' meters, and how much of it
admission charged, for a window. The freeze lets effort_report have no
binary of its own (docs/rules/style/freeze-python.md), so it runs from
here, beside the draws it explains.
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
import effort_report  # noqa: E402
import foreman  # noqa: E402

DEFAULT_RUNS = "~/.cache/dcfs/foreman-runs"
STAMP = "%Y-%m-%dT%H:%M:%SZ"


def agent_of(session):
    """The agent column of a session, as cost_data.pool_label wants it: the
    backend foreman recorded in tokens.json (foreman.session_backend). A
    backend cost_data does not know is a ValueError, which draws turns into a
    note on that run."""
    backend = foreman.session_backend(session)
    if backend not in cost_data.BACKEND_AGENTS:
        raise ValueError("unknown backend %r" % backend)
    return cost_data.BACKEND_AGENTS[backend]


def stamp(seconds):
    return datetime.datetime.fromtimestamp(
        seconds, datetime.timezone.utc).strftime(STAMP)


def read_tokens(path):
    """The sessions in the tokens.json at `path`, and the coordinator it
    names (foreman writes it, lower-cased here; None for a run that names
    none). The shape is checked here, in one place: an object whose
    `sessions` is a list of objects, each with a string `model` and a
    `usage` object. Anything else is a ValueError."""
    with open(path, encoding="utf-8") as f:
        body = json.load(f)
    sessions = body.get("sessions") if isinstance(body, dict) else None
    if not isinstance(sessions, list) or not all(
            isinstance(s, dict) and isinstance(s.get("model"), str)
            and isinstance(s.get("usage"), dict)
            and isinstance(s.get("duration_s") or 0, (int, float))
            for s in sessions):
        raise ValueError("not the shape foreman writes")
    name = body.get("coordinator")
    return sessions, (name.lower() if isinstance(name, str) and name
                      else None)


def run_draws(path, notes):
    """The draws of the run whose tokens.json is `path`, as ([(pool, tokens)],
    start, end, coordinator). It raises OSError or ValueError for a
    tokens.json it cannot read or whose shape is not foreman's; `notes` gets
    a note per session without a token count, only for a run that is read."""
    end = os.path.getmtime(path)
    sessions, coordinator = read_tokens(path)
    before = os.path.join(os.path.dirname(path), "usage.before")
    if os.path.isfile(before):
        start = os.path.getmtime(before)
    else:
        start = end - sum(s.get("duration_s") or 0 for s in sessions)
    pools = {}
    for session in sessions:
        # A run is dated by its start, as a ledger row by its dispatch.
        pool = cost_data.pool_label(agent_of(session), session["model"],
                                    stamp(start))
        if pool == cost_data.UNPOOLED:
            continue
        total = cost_data.tokens_of_session(session)["total"]
        if total is None:
            notes.append("%s: a %s session reports no token count"
                         % (path, session["model"]))
            continue
        pools[pool] = pools.get(pool, 0) + total
    return sorted(pools.items()), start, end, coordinator


def draws(runs, now, hours, notes=None):
    """The draws of the runs in `runs` that ended in the last `hours` hours
    before `now` (a timezone-aware time): a list of {pool, run, step,
    start, end, tokens}, with `coordinator` where the run names one, in run
    then pool order.

    A run still going has no tokens.json and is not seen. A tokens.json
    that cannot be read, or is not of the shape foreman writes, is dropped
    whole with a note, and so is a missing `runs` directory.
    """
    notes = [] if notes is None else notes
    since = now.timestamp() - hours * 3600
    found = []
    try:
        names = sorted(os.listdir(runs))
    except OSError as e:
        notes.append("%s: %s" % (runs, type(e).__name__))
        return found
    for name in names:
        path = os.path.join(runs, name, "tokens.json")
        if not os.path.isfile(path) or os.path.getmtime(path) < since:
            continue
        mine = []
        try:
            pools, start, end, coordinator = run_draws(path, mine)
        except (OSError, ValueError) as e:
            notes.append("%s: %s" % (path, type(e).__name__))
            continue
        notes.extend(mine)
        for pool, tokens in pools:
            record = {"pool": pool, "run": name,
                      "step": base.base_step(name), "start": stamp(start),
                      "end": stamp(end), "tokens": tokens}
            if coordinator is not None:
                record["coordinator"] = coordinator
            found.append(record)
    return found


def main(argv, stdout=sys.stdout, stderr=sys.stderr, now=None):
    if argv[:1] == ["effort-report"]:
        # An operator command, not a draws run: the report's own exit code
        # (0, 1 a bad time or pools file, 2 a bad argument) is the answer.
        return effort_report.main(argv[1:], stdout, stderr)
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
