# SPDX-License-Identifier: MIT
"""Whether a foreman job may start now (F430, F494).

    admission.py check (--pool NAME | --model MODEL) --priority N
        [--cost-rate R] [--queued-at WHEN] [--running PROVIDER_OR_MODEL ...]
        [--running-from-proc ROOT [--exclude-pid PID ...]] [--queued JSON]
        [--pools FILE] [--history FILE] [--now WHEN] [--availability FILE]
        [--deciding]

With --model, a live model_chain mark on the model's provider, on the model
or on its variant refuses the job, named or picked; the provider's
`@non-deciding` mark refuses it unless --deciding.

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

# python3 -I does not put the script's directory on sys.path.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import model_chain  # noqa: E402

DEFAULT_POOLS = "~/.config/dcfs/pools.toml"
DEFAULT_HISTORY = "~/.cache/dcfs-dashboard/pools_history.json"
PACED_KINDS = ("weekly", "monthly", "daily")
DEFAULT_TARGET = 95
# The names the claude backend takes besides claude-* ids (foreman.py,
# CLAUDE_MODEL_ALIASES).
CLAUDE_ALIASES = ("haiku", "sonnet", "opus", "fable", "opusplan")
BURN_WINDOW = datetime.timedelta(hours=1)
# A reading older than this says nothing of the pool now.
STALE = datetime.timedelta(days=1)

Decision = collections.namedtuple("Decision", "admitted reason")


def parse_time(text):
    """A UTC time from the meters' `2026-11-04T12:00:00Z`."""
    return datetime.datetime.fromisoformat(
        text.replace("Z", "+00:00")).astimezone(datetime.timezone.utc)


def provider_of(model):
    """The provider of a model id such as `ollama-cloud/NAME`: the part
    before the slash, lower case; `claude` for a bare `claude-...` id, and the
    whole id when it has neither."""
    head = model.strip().split("/", 1)[0].lower()
    if head == model_chain.MAX_ROUTE or (
            "/" not in model and (head.startswith("claude-")
                                  or head in CLAUDE_ALIASES)):
        return "claude"
    return head


def mark_entry(model):
    """`model` as a model_chain entry: a bare Claude name is on the `max`
    route, whose marks (`max`, `max/NAME`) cover it."""
    name = model.strip().split("[")[0]
    if "/" not in name and (name.lower().startswith("claude-")
                            or name.lower() in CLAUDE_ALIASES):
        return model_chain.MAX_ROUTE + "/" + name
    return name


def pools_of(model, pools):
    """The pools whose `providers` list the provider of `model`."""
    provider = provider_of(model)
    return [pool for pool in pools if provider in
            [name.lower() for name in pool.get("providers", ())]]


def running_models(proc_root, exclude):
    """One list of route-qualified model entries (job_entries) per foreman
    process
    in `proc_root` (/proc) whose pid is not in `exclude`: a python running
    foreman.py. A process is one job, whatever its models. Counted from
    /proc, which lags no refresh."""
    jobs = []
    for pid in os.listdir(proc_root):
        if not pid.isdigit() or int(pid) in exclude:
            continue
        try:
            with open(os.path.join(proc_root, pid, "cmdline"), "rb") as f:
                text = f.read().decode(errors="replace")
        except OSError:  # the process exited
            continue
        argv = text.rstrip("\0").split("\0")
        if not (os.path.basename(argv[0]).startswith("python")
                and any(os.path.basename(a) == "foreman.py"
                        for a in argv[1:4])):
            continue
        entries = job_entries(argv)
        if entries:
            jobs.append(entries)
    return jobs


def choose_backend(backend, model):
    """foreman.py's choose_backend: the backend as given, or by the model
    (a slash is opencode's, a Claude name the claude backend's, any other
    name agy's)."""
    if backend != "auto":
        return backend
    name = model.split("[")[0]
    if "/" in name:
        return "opencode"
    if name in CLAUDE_ALIASES or name.startswith("claude-"):
        return "claude"
    return "agy"


def backend_entry(backend, model):
    """`model` as the entry of `backend`'s route."""
    return ({"claude": "max/", "agy": "agy/"}.get(backend, "")
            + model.split("[")[0])


def job_entries(argv):
    """The model_chain entries of the foreman run `argv`, as foreman.py
    resolves its backends: the worker's, and unless the run is --single or
    --read-only the review's (the backend defaults to agy; the model to
    haiku for claude, else the worker's, and an agy review of a worker that
    is not agy's has none, which foreman refuses)."""
    values = {name: (flag_values(argv, (name,)) or [None])[-1]
              for name in ("--model", "--backend", "--review-model",
                           "--review-backend")}
    model = values["--model"]
    if not model:
        return []
    backend = choose_backend(values["--backend"] or "auto", model)
    entries = [backend_entry(backend, model)]
    if "--single" in argv or "--read-only" in argv:
        return entries
    review_backend = values["--review-backend"] or "agy"
    review_model = values["--review-model"]
    if not review_model:
        if review_backend == "claude":
            review_model = "haiku"
        elif review_backend == "opencode" or backend == "agy":
            review_model = model
    if review_model:
        entries.append(backend_entry(review_backend, review_model))
    return entries


def flag_values(argv, names):
    """The values of the flags `names` in `argv`, `--flag V` or `--flag=V`."""
    values = []
    for index, arg in enumerate(argv):
        name, equals, value = arg.partition("=")
        if name in names:
            value = value if equals else (
                argv[index + 1] if index + 1 < len(argv) else "")
            if value:
                values.append(value)
    return values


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
    if hours <= 0:
        return None
    return (run[-1]["used_pct"] - run[0]["used_pct"]) / hours


def concurrency_refusal(pool, running):
    """The reason `pool` is at its concurrency limit, or None."""
    limit = pool.get("concurrency")
    if limit is None:
        return None
    providers = {name.lower() for name in pool.get("providers", ())}
    count = sum(
        1 for job in running
        if any(provider_of(m) in providers
               for m in ([job] if isinstance(job, str) else job)))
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
    if not latest.get("resets"):
        return ("the last reading of %s names no reset time, which is no "
                "answer: refused" % name)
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


def admit_model(model, pools, history, job, running, queued, now):
    """Whether `job` on `model` may start: every pool of the model's
    provider must admit it, and the first to refuse says why. A model of no
    pool is admitted: no pool, no admission control."""
    for pool in pools_of(model, pools):
        decision = admit(pool, history, job, running, queued, now)
        if not decision.admitted:
            return decision
    return Decision(True, "admitted")


def mark_refusal(model, availability, deciding, now):
    """Why a model_chain mark refuses `model`, or None. An unreadable marks
    file raises model_chain.ChainError; a file that does not exist is no
    marks."""
    blocked = model_chain.Availability(availability).blocking(
        mark_entry(model), now, deciding=deciding)
    if blocked is None:
        return None
    return "%s is marked exhausted: %s" % (
        model, model_chain.describe_mark(*blocked))


def expand(path):
    """`path` with a leading ~ made the HOME of the environment; None for a
    ~ path when HOME is not set (expanduser would take the password
    database's home, the real one, in an environment that names none)."""
    if path.startswith("~"):
        home = os.environ.get("HOME")
        return None if not home else home + path[1:]
    return path


def read_pools(path):
    """The [[pool]] tables of the pools file, over the seed's. A named file
    that does not exist or cannot be read is an InputError, which main
    answers with a refusal: a wrong DCFS_POOLS would otherwise turn off every
    limit. Only the default file may be missing (the seed then stands)."""
    real = expand(path)
    try:
        if real is None:
            raise FileNotFoundError(path)
        return model_chain.load_config(
            model_chain.config_seed("pools.toml"), real,
            expand(DEFAULT_POOLS)).get("pool", [])
    except (OSError, ValueError) as error:
        raise InputError("pools file", error) from error


def read_history(path):
    """The readings of pools_history.json; none when the file does not exist
    yet, so a pace pool has no reading and refuses."""
    try:
        return read_json(path, "history")
    except InputError as error:
        if isinstance(error.__cause__, FileNotFoundError):
            return []
        raise


def read_json(path, what):
    try:
        real = expand(path)
        if real is None:
            raise FileNotFoundError(path)
        with open(real, encoding="utf-8") as f:
            return json.load(f)
    except (OSError, ValueError) as error:
        raise InputError(what, error) from error


class InputError(Exception):
    """An input main could not read: no answer, so the job is refused."""


def main(argv, stdout=sys.stdout, stderr=sys.stderr):
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = parser.add_subparsers(dest="command", required=True)
    check = sub.add_parser("check", help="may this job start now")
    which = check.add_mutually_exclusive_group(required=True)
    which.add_argument("--pool", help="the pool to judge the job by")
    which.add_argument("--model", help="the job's model; its provider's "
                       "pools judge it")
    check.add_argument("--priority", type=int, required=True)
    check.add_argument("--cost-rate", type=float, default=0.0,
                       help="the job's expected points an hour")
    check.add_argument("--queued-at", default="")
    check.add_argument("--running", action="append", default=[],
                       help="a running job's provider or model; repeatable")
    check.add_argument("--exclude-pid", type=int, action="append",
                       default=[], help="a pid not to count: the calling "
                       "foreman's own; repeatable")
    check.add_argument("--running-from-proc", default=None, metavar="ROOT",
                       help="count the running foreman jobs in ROOT "
                       "(/proc) as well")
    check.add_argument("--queued", default="[]",
                       help="JSON list of {pool, priority, queued_at}")
    check.add_argument("--pools", default=os.environ.get(
        "DCFS_POOLS", DEFAULT_POOLS))
    check.add_argument("--history", default=DEFAULT_HISTORY)
    check.add_argument("--now", default=None)
    check.add_argument("--availability", default=None,
                       help="the model_chain marks file (default: as "
                       "model_chain.py)")
    check.add_argument("--deciding", action="store_true",
                       help="the job is a deciding review")
    args = parser.parse_args(argv)
    try:
        pools = read_pools(args.pools)
        history = read_history(args.history)
        queued = json.loads(args.queued)
        if not (isinstance(queued, list) and all(
                isinstance(q, dict) and isinstance(q.get("pool"), str)
                and isinstance(q.get("priority"), (int, float))
                for q in queued)):
            raise InputError("--queued list (each element needs a `pool` "
                             "string and a numeric `priority`)", None)
    except (OSError, ValueError, InputError) as error:
        print("admission: cannot read the %s, which is no answer: refused"
              % (error.args[0] if isinstance(error, InputError)
                 else "pools or queue"), file=stderr)
        return 1
    now = (parse_time(args.now) if args.now
           else datetime.datetime.now(datetime.timezone.utc))
    job = {"priority": args.priority, "cost_rate": args.cost_rate,
           "queued_at": args.queued_at}
    running = list(args.running)
    if args.running_from_proc:
        running += running_models(
            args.running_from_proc, {os.getpid(), *args.exclude_pid})
    if args.model:
        try:
            why = mark_refusal(
                args.model,
                model_chain.state_path(args.availability, os.environ),
                args.deciding, now)
        except model_chain.ChainError as error:
            print("admission: cannot read the marks (%s), which is no "
                  "answer: refused" % error, file=stderr)
            return 1
        if why:
            print("admission: %s" % why, file=stderr)
            return 1
        decision = admit_model(args.model, pools, history, job, running,
                               queued, now)
        label = args.model
    else:
        pool = next((p for p in pools if p.get("name") == args.pool), None)
        if pool is None:
            print("admission: no pool named %s, which is no answer: refused"
                  % args.pool, file=stderr)
            return 1
        decision = admit(pool, history, job, running, queued, now)
        label = args.pool
    if not decision.admitted:
        print("admission: %s" % decision.reason, file=stderr)
        return 1
    print("admitted: %s" % label, file=stdout)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
