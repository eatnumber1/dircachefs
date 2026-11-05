# SPDX-License-Identifier: MIT
"""Whether a foreman job may start now (F430, F494).

    admission.py check --pool NAME --priority N [--cost-rate R]
        [--queued-at WHEN] [--running PROVIDER_OR_MODEL ...]
        [--queued JSON] [--pools FILE] [--history FILE] [--now WHEN]

Exit 0 and "admitted" when the job may start; exit 1 and the reason on
stderr when not. Nothing running is ever stopped: the check is made at
dispatch only.

A pool with a pace target (kind weekly, monthly or daily) admits a job when
the burn over the last hour plus the job's own expected rate fits the budget
rate, (target - used) / hours to the reset, both in points an hour. A pace
pool with no reading of the last day is no answer and refuses
(docs/rules/process/fail-no-answer.md). A pool with a `concurrency` key
admits a job only while fewer jobs run on its `providers` than that. A
higher-priority job queued for the same pool goes first (lower number is
higher; the same number, the older). The functions take plain values and read
no file; main finds them. See README.md in this directory, "admission".
"""

import argparse
import collections
import datetime
import json
import os
import sys
import tomllib

DEFAULT_POOLS = "~/.config/dcfs/pools.toml"
DEFAULT_HISTORY = "~/.cache/dcfs-dashboard/pools_history.json"
PACED_KINDS = ("weekly", "monthly", "daily")
DEFAULT_TARGET = 95
BURN_WINDOW = datetime.timedelta(hours=1)
# A reading older than this says nothing of the pool now.
STALE = datetime.timedelta(days=1)

Decision = collections.namedtuple("Decision", "admitted reason")


def parse_time(text):
    """A UTC time from the meters' `2026-11-04T12:00:00Z`."""
    return datetime.datetime.fromisoformat(
        text.replace("Z", "+00:00")).astimezone(datetime.timezone.utc)


def provider_of(model):
    """The provider of a model id such as `ollama-cloud/kimi-k3`: the part
    before the slash, or the whole id when it has none."""
    return model.split("/", 1)[0]


def budget_rate(used, target, resets, now):
    """Points an hour a pool may still burn to be at `target` at its reset:
    (target - used) / hours to `resets`, 0 when it is past the target or the
    reset has come."""
    hours = (parse_time(resets) - now).total_seconds() / 3600.0
    if hours <= 0 or used >= target:
        return 0.0
    return (target - used) / hours


def pool_readings(history, pool):
    """The readings of `pool`, oldest first."""
    rows = [(parse_time(row["when"]), row) for row in history
            if row.get("pool") == pool]
    return [row for _, row in sorted(rows, key=lambda pair: pair[0])]


def burn_rate(history, pool, now):
    """Points an hour `pool` rose over the last hour, or None when fewer than
    two readings fall in the window. A drop (a reset) starts it afresh."""
    start = now - BURN_WINDOW
    rows = [row for row in pool_readings(history, pool)
            if start <= parse_time(row["when"]) <= now]
    if len(rows) < 2:
        return None
    run = [rows[-1]]
    for row in reversed(rows[:-1]):
        if row["used_pct"] > run[0]["used_pct"]:
            break
        run.insert(0, row)
    if len(run) < 2:
        return None
    hours = (parse_time(run[-1]["when"])
             - parse_time(run[0]["when"])).total_seconds() / 3600.0
    return (run[-1]["used_pct"] - run[0]["used_pct"]) / hours


def concurrency_refusal(pool, running):
    """The reason `pool` is at its concurrency limit, or None."""
    limit = pool.get("concurrency")
    if limit is None:
        return None
    providers = set(pool.get("providers", ()))
    count = sum(1 for job in running if provider_of(job) in providers)
    if count >= limit:
        return ("pool %s is at its concurrency limit: %d running on %s, "
                "limit %d" % (pool["name"], count,
                              "/".join(sorted(providers)), limit))
    return None


def priority_refusal(pool, job, queued):
    """The reason a queued job of the same pool goes before `job`, or
    None."""
    mine = (job["priority"], job.get("queued_at", ""))
    for other in queued:
        if other.get("pool") != pool["name"]:
            continue
        theirs = (other["priority"], other.get("queued_at", ""))
        if theirs < mine:
            return ("a job queued for %s goes first: priority %s queued %s"
                    % (pool["name"], other["priority"],
                       other.get("queued_at", "earlier")))
    return None


def budget_refusal(pool, history, job, now):
    """The reason the burn plus the job does not fit `pool`'s budget, or
    None. A pool that is not paced has no budget."""
    if pool.get("kind") not in PACED_KINDS:
        return None
    name = pool["name"]
    readings = [row for row in pool_readings(history, name)
                if now - parse_time(row["when"]) <= STALE]
    if not readings:
        return ("no reading of %s in the last day, which is no answer: "
                "refused" % name)
    latest = readings[-1]
    budget = budget_rate(latest["used_pct"], pool.get("target",
                                                      DEFAULT_TARGET),
                         latest["resets"], now)
    burn = burn_rate(history, name, now) or 0.0
    cost = job.get("cost_rate", 0.0)
    if burn + cost > budget + 1e-9:
        return ("%s budget is %.2f points an hour, the burn %.2f plus the "
                "job's %.2f does not fit" % (name, budget, burn, cost))
    return None


def admit(pool, history, job, running, queued, now):
    """Whether `job` may start in `pool` now: a Decision."""
    reason = (concurrency_refusal(pool, running)
              or priority_refusal(pool, job, queued)
              or budget_refusal(pool, history, job, now))
    return Decision(reason is None, reason or "admitted")


def read_json(path, what):
    try:
        with open(os.path.expanduser(path), encoding="utf-8") as f:
            return json.load(f)
    except (OSError, ValueError) as error:
        raise InputError(what, error) from error


class InputError(Exception):
    """An input main could not read: no answer, so the job is refused."""


def main(argv, stdout=sys.stdout, stderr=sys.stderr):
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = parser.add_subparsers(dest="command", required=True)
    check = sub.add_parser("check", help="may this job start now")
    check.add_argument("--pool", required=True)
    check.add_argument("--priority", type=int, required=True)
    check.add_argument("--cost-rate", type=float, default=0.0,
                       help="the job's expected points an hour")
    check.add_argument("--queued-at", default="")
    check.add_argument("--running", action="append", default=[],
                       help="a running job's provider or model; repeatable")
    check.add_argument("--queued", default="[]",
                       help="JSON list of {pool, priority, queued_at}")
    check.add_argument("--pools", default=os.environ.get(
        "DCFS_POOLS", DEFAULT_POOLS))
    check.add_argument("--history", default=DEFAULT_HISTORY)
    check.add_argument("--now", default=None)
    args = parser.parse_args(argv)
    try:
        with open(os.path.expanduser(args.pools), "rb") as f:
            pools = tomllib.load(f).get("pool", [])
        history = read_json(args.history, "history")
        queued = json.loads(args.queued)
    except (OSError, ValueError, InputError) as error:
        print("admission: cannot read the %s, which is no answer: refused"
              % (error.args[0] if isinstance(error, InputError)
                 else "pools or queue"), file=stderr)
        return 1
    pool = next((p for p in pools if p.get("name") == args.pool), None)
    if pool is None:
        print("admission: no pool named %s, which is no answer: refused"
              % args.pool, file=stderr)
        return 1
    now = (parse_time(args.now) if args.now
           else datetime.datetime.now(datetime.timezone.utc))
    job = {"priority": args.priority, "cost_rate": args.cost_rate,
           "queued_at": args.queued_at}
    decision = admit(pool, history, job, args.running, queued, now)
    if not decision.admitted:
        print("admission: %s" % decision.reason, file=stderr)
        return 1
    print("admitted: %s" % args.pool, file=stdout)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
