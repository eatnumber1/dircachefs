# SPDX-License-Identifier: MIT
"""Whether a foreman job may start now (F430, F494).

    admission.py check (--pool NAME | --model MODEL) --priority N
        [--cost-rate R] [--runs DIR] [--turn cold|warm] [--queued-at WHEN]
        [--running PROVIDER_OR_MODEL ...]
        [--running-from-proc ROOT [--exclude-pid PID ...]] [--queued JSON]
        [--pools FILE] [--history FILE] [--now WHEN] [--availability FILE]
        [--deciding] [--api-ledger FILE] [--coordinator NAME [--classes FILE]]
        [--cost-bound-points P] [--reservations FILE]
        [--reservation-id ID] [--reservation-owner OWNER]
        [--job-kind KIND] [--cost-measurements FILE]
    admission.py reservation-report [--reservations FILE] [--now WHEN]

With --model, a live model_chain mark on the model's provider, on the model
or on its variant refuses the job, named or picked; the provider's
`@non-deciding` mark refuses it unless --deciding. An `api/MODEL` job is
refused on a poisoned --api-ledger and when no pool paces it.

Exit 0 and "admitted" when the job may start; exit 1 and the reason on
stderr when not. Nothing running is ever stopped: the check is made at
dispatch only.

Main 370/379: otherwise-fit work starts unless a checked preferred-work
schedule demonstrates quota or single-slot service displacement before expiry.
Burn, pace, class shares and queue age do not prove that displacement.
Coordinator classes remain fallback ranks; structured work claims carry
priority and expiry through prerequisites. No running turn is preempted.
Physical ceilings (including russ's configured reserve), freshness, marks and
concurrency checks remain. See admission_policy.py and README.md, "admission".

Metered admission reserves an explicit whole-job envelope under the shared
lock, or the measured maximum for the pool and job kind. With neither,
otherwise-fit work is admitted uncharged and records a cost-unbounded event
(Main 376, 378), never a fictional zero envelope or a median-rate price.
Unknown provider coverage (Main 374) holds charges until reset; newer meters
alone do not release them. Cited measured lag plus a recorded completion and
covering same-window meter permit release. window_seconds = 0 retains no
charge. The report
shows the meter observations, conservative accounted points and hold events.
The online witness uses supplied pinned commitments, not a global route planner.
"""

import argparse
import collections
import datetime
import json
import os
import statistics
import sys
import uuid

# python3 -I does not put the script's directory on sys.path.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import api_credit  # noqa: E402
import admission_reservations  # noqa: E402
import admission_policy  # noqa: E402
import admission_dependencies as dependencies  # noqa: E402
import admission_funding as funding  # noqa: E402
import admission_chain  # noqa: E402
import deferred_launch  # noqa: E402
import tell  # noqa: E402
import model_chain  # noqa: E402
import priority_class  # noqa: E402

DEFAULT_POOLS = "~/.config/dcfs/pools.toml"
DEFAULT_CLASSES = priority_class.DEFAULT_CLASSES
class_of = priority_class.class_of
DEFAULT_RUNS = "~/.cache/dcfs/foreman-runs"
DEFAULT_HISTORY = "~/.cache/dcfs-dashboard/pools_history.json"
DEFAULT_RESERVATIONS = "~/.cache/dcfs/admission_reservations.json"
DEFAULT_SESSIONS = "~/.cache/dcfs"
DEFAULT_MEASUREMENTS = "~/.cache/dcfs-dashboard/cost_measurements.json"
DEFAULT_COVERAGE = os.path.join(os.path.dirname(__file__), "config",
                                "meter_coverage.json")
# The turn-log span measure reads: the pools' longest window, a week.
MEASURE_SPAN = datetime.timedelta(days=7)
PACED_KINDS = ("weekly", "monthly", "daily")
DEFAULT_TARGET = 95
# The names the claude backend takes besides claude-* ids (foreman.py,
# CLAUDE_MODEL_ALIASES).
CLAUDE_ALIASES = ("haiku", "sonnet", "opus", "fable", "opusplan")
# The meters move in whole points (Claude week: 100 of its 105 changes in the
# history are +1, one about every 1.09 hours), so a window of an hour reads 0
# or 2 where the burn is 1 (17% of its one-hour windows read 0); six hours is
# within 1/6 point an hour of the truth.
BURN_WINDOW = datetime.timedelta(hours=6)
# A weekly pool's length, over which a reserve shrinks to nothing.
WEEK_HOURS = 168.0
# The runs and readings an estimate of a job's cost is measured over.
COST_WINDOW = datetime.timedelta(hours=24)
# About the tokens a coordinator's cold resume writes at least: the first
# message after a gap over the cache's hour wrote 68,983 and 70,230 tokens on
# foreman 24 (docs/plan/notes/cache-gaps-2026-11-09.md); the 458 such messages
# of the transcripts averaged 200,000.
COLD_RESUME_TOKENS = 70000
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


API_PROVIDER = "api"


def ledger_refusal(model, ledger):
    """Why the Anthropic API credit ledger `ledger` bars an `api/MODEL` job,
    or None: a poisoned ledger may count less than was spent, which is no
    answer (docs/rules/process/fail-no-answer.md), and a ledger path that
    cannot be resolved (None: `~` with no HOME) is none either. Any other
    model is not barred."""
    if provider_of(model) != API_PROVIDER:
        return None
    if ledger is None:
        return ("the Anthropic API credit ledger cannot be found (no HOME), "
                "which is no answer: refused")
    reason = api_credit.poisoned(ledger)
    if reason is None:
        return None
    return ("the Anthropic API credit ledger is poisoned (%s), which is no "
            "answer: refused" % reason)


def mark_entry(model):
    """`model` as a model_chain entry: a bare Claude name is on the `max`
    route, whose marks (`max`, `max/NAME`) cover it."""
    name = model.strip().split("[")[0]
    if "/" not in name and (name.lower().startswith("claude-")
                            or name.lower() in CLAUDE_ALIASES + ("claude",)):
        return model_chain.MAX_ROUTE + "/" + name
    return name


def pools_of(model, pools):
    """The pools whose `providers` list the provider of `model`, or whose
    `routes` name a prefix of its entry: agy serves the Gemini models and
    the Claude and GPT models from two weekly meters, so the provider `agy`
    cannot tell the pools apart (`agy/gemini`, `agy/claude`, `agy/gpt`)."""
    provider = provider_of(model)
    entry = model.strip().lower()
    return [pool for pool in pools if provider in
            [name.lower() for name in pool.get("providers", ())]
            or any(entry.startswith(route.lower())
                   for route in pool.get("routes", ()))]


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


def pool_target(pool, resets, now):
    """The percent `pool` may reach by its reset: its `target` (default 95)
    less its `reserve`, in points, scaled by the share of the week left, so
    the reserve is whole at the start of the week and gone at the reset."""
    target = pool.get("target", DEFAULT_TARGET)
    reserve = pool.get("reserve", 0)
    hours = (parse_time(resets) - now).total_seconds() / 3600.0
    left = min(max(hours / pool.get("period_hours", WEEK_HOURS), 0.0), 1.0)
    return target - reserve * left


def pace_line(pool, resets, now):
    """The percent `pool` would be at if it drew evenly to its target: the
    target by the share of the period gone."""
    hours = (parse_time(resets) - now).total_seconds() / 3600.0
    gone = 1.0 - min(max(hours / pool.get("period_hours", WEEK_HOURS), 0.0),
                     1.0)
    return pool.get("target", DEFAULT_TARGET) * gone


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
    """Points an hour `pool` rose over the last six hours, or None when fewer
    than two readings fall in the window. A drop (a reset) starts it afresh."""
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
    if isinstance(limit, bool) or not isinstance(limit, (int, float)):
        return ("pool %s has a concurrency limit that is not a number "
                "(%r): refused" % (pool["name"], limit))
    providers = {name.lower() for name in pool.get("providers", ())}
    count = sum(
        1 for job in running
        if any(provider_of(m) in providers
               for m in ([job] if isinstance(job, str) else job)))
    # `not count < limit`, not `count >= limit`: a limit of nan compares
    # false with both, and must refuse.
    if not count < limit:
        return ("pool %s is at its concurrency limit: %d running on %s, "
                "limit %s" % (pool["name"], count,
                              "/".join(sorted(providers)), limit))
    return None


def priority_refusal(pool, job, queued, history, now):
    rows = [row for row in pool_readings(history, pool["name"])
            if parse_time(row["when"]) <= now and row.get("resets")]
    if not rows:
        return None
    ceiling = pool_target(pool, rows[-1]["resets"], now)
    return admission_policy.scarcity_refusal(
        pool, history, job, queued, now, ceiling)


def cost_estimate(name, history, draws, now, turn=None, coordinator=None):
    """The points an hour a job is estimated to add to pool `name`: the
    points of the median run in `draws` (pool_draws records) that ended in
    the last day on that pool, spread over the burn window, which is the
    basis the burn is read on. The runs are the foreman jobs the job's own
    coordinator launched (a draw's `coordinator`; a coordinator's turns
    write no tokens.json, so a turn is priced at the median of its jobs)
    where it has any, else the pool's: one large
    run of another coordinator's does not price every job (Main,
    2026-11-11 12:47 PST). A run's points are its tokens at the pool's
    measured points a token: the points its meter rose over the day (a drop
    is a reset and counts for nothing) per token drawn. 0.0 where there is
    nothing to measure: no run, or a meter that did not rise. It is an
    estimate, not a reading: the meter is the authority. For a coordinator's
    cold resume (`turn`) the run is at least COLD_RESUME_TOKENS, where there is
    a rate to cost it at: with no run or no rise the estimate is 0.0 even
    cold, since tokens need a measured points a token to become points."""
    start = now - COST_WINDOW
    runs = [d for d in draws if d.get("pool") == name
            and start <= parse_time(d["end"]) <= now and d.get("tokens")]
    tokens = [d["tokens"] for d in runs]
    who = (coordinator or "").lower()
    own = [d["tokens"] for d in runs if who and d.get("coordinator") == who]
    rows = [row for row in pool_readings(history, name)
            if start <= parse_time(row["when"]) <= now]
    rise = sum(max(b["used_pct"] - a["used_pct"], 0)
               for a, b in zip(rows, rows[1:]))
    if not tokens or rise <= 0:
        return 0.0
    size = statistics.median(own or tokens)
    if turn == "cold":
        size = max(size, COLD_RESUME_TOKENS)
    return (size * rise / sum(tokens)
            / (BURN_WINDOW.total_seconds() / 3600.0))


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
    ceiling = pool_target(pool, latest["resets"], now)
    reserved = job.get("reserved_points", {}).get(name, 0.0)
    cost_bound = job.get("cost_bounds", {}).get(name,
                                              job.get("cost_bound_points"))
    if (not admission_reservations.points(reserved)
            or (cost_bound is not None
                and not admission_reservations.points(cost_bound))):
        return ("%s has invalid reservation points, which is no answer: refused"
                % name)
    if latest["used_pct"] + reserved + (cost_bound or 0.0) > ceiling:
        return ("%s at %.1f%% plus %.2f reserved and %.2f job points exceeds "
                "its ceiling of %.1f%%: refused"
                % (name, latest["used_pct"], reserved, cost_bound or 0.0,
                   ceiling))
    if latest["used_pct"] >= ceiling:
        return ("%s is at %.1f%%, at its ceiling of %.1f%% (the target "
                "less the reserve): refused" % (name, latest["used_pct"],
                                                ceiling))
    return None


def admit(pool, history, job, running, queued, now):
    """Whether `job` may start in `pool` now: a Decision."""
    # No burn/share/age refusal: only physical constraints or an explicit
    # before-expiry preferred-work witness can withhold otherwise-fit work.
    reason = (concurrency_refusal(pool, running)
              or budget_refusal(pool, history, job, now)
              or priority_refusal(pool, job, queued, history, now))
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


def turn_logs(sessions, pools, now):
    """The logged reads of coordinator sessions in the
    directory `sessions` over the last MEASURE_SPAN, by pool of each
    session's model: {pool: {session: [(seconds, "start"|"finish", cached
    reads)]}}, admission_reservations.measure's input. Claude result usage
    has no timestamp: only a complete pair of dcfs_turn stamps can place it
    in a meter interval (Main 381). Unstamped Claude logs remain unpriced."""
    since = (now - MEASURE_SPAN).timestamp()
    logs = {}
    for name in sorted(os.listdir(sessions)):
        if not name.endswith(admission_policy.SESSION_SUFFIX):
            continue
        state = os.path.join(sessions, name)
        try:
            with open(state, encoding="utf-8") as stream:
                session = json.load(stream)
        except (OSError, ValueError):
            continue
        if (not isinstance(session, dict)
                or session.get("backend") not in ("opencode", "claude")
                or not isinstance(session.get("model"), str)):
            continue
        events = []
        try:
            with open(state + ".turns.jsonl", encoding="utf-8",
                      errors="replace") as stream:
                if session["backend"] == "claude":
                    events = claude_turn_events(stream, since)
                else:
                    for line in stream:
                        event = step_event(line, since)
                        if event is not None:
                            events.append(event)
        except OSError:
            continue
        label = name[:-len(admission_policy.SESSION_SUFFIX)]
        for pool in pools_of(session["model"], pools):
            logs.setdefault(pool["name"], {})[label] = events
    return logs


def claude_turn_events(lines, since):
    """Place result cache reads at completed turns' end, never at file mtime.

    The result's usage totals the request usage; assistant message usage is
    deliberately not added again. Missing end stamps cannot prove completion
    or a service envelope, so they yield no measurement.
    """
    events = []
    started = None
    reads = 0
    for line in lines:
        try:
            event = json.loads(line)
        except ValueError:
            continue
        if not isinstance(event, dict):
            continue
        if event.get("type") == "dcfs_turn":
            stamp = event.get("timestamp")
            valid = admission_reservations.points(stamp)
            seconds = stamp / 1000.0 if valid else None
            if event.get("event") == "start":
                started = seconds if valid and seconds >= since else None
                reads = 0
            elif event.get("event") == "end":
                if (started is not None and valid and seconds > started
                        and reads > 0):
                    events.extend([(started, "turn", 0),
                                   (seconds, "finish", reads)])
                started = None
                reads = 0
        elif event.get("type") == "result" and started is not None:
            usage = event.get("usage")
            if isinstance(usage, dict):
                count = usage.get("cache_read_input_tokens")
                if admission_reservations.points(count):
                    reads += count
    return events


def step_event(line, since):
    """(seconds, kind, cached reads) of an opencode step_start or
    step_finish line, or of foreman_session's stamp of a turn's start
    ("turn"), at or after `since`; else None."""
    try:
        event = json.loads(line)
    except ValueError:
        return None
    if not isinstance(event, dict) or event.get("type") not in (
            "step_start", "step_finish", "dcfs_turn"):
        return None
    stamp = event.get("timestamp")
    if (not isinstance(stamp, (int, float)) or isinstance(stamp, bool)
            or stamp / 1000.0 < since):
        return None
    if event["type"] == "dcfs_turn":
        return ((stamp / 1000.0, "turn", 0) if event.get("event") == "start"
                else None)
    if event["type"] == "step_start":
        return (stamp / 1000.0, "start", 0)
    part = event.get("part") if isinstance(event.get("part"), dict) else {}
    tokens = part.get("tokens") if isinstance(part.get("tokens"), dict) else {}
    cache = tokens.get("cache") if isinstance(tokens.get("cache"), dict) else {}
    reads = cache.get("read")
    return (stamp / 1000.0, "finish",
            reads if admission_reservations.points(reads) else 0)


def read_history(path):
    """The readings of pools_history.json; none when the file does not exist
    yet, so a pace pool has no reading and refuses."""
    try:
        return read_json(path, "history")
    except InputError as error:
        if isinstance(error.__cause__, FileNotFoundError):
            return []
        raise


def read_classes(path):
    """priority_class.read_classes, an InputError where the table cannot be
    read: a wrong table would otherwise give every coordinator the exemption
    of class 1 or none of it."""
    try:
        return priority_class.read_classes(path)
    except (OSError, ValueError, TypeError) as error:
        raise InputError("priority classes", error) from error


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


def read_draws(runs, now):
    """The draws of the last day in `runs` (pool_draws); none where the
    runs cannot be read, which leaves the job's cost at zero."""
    if runs is None:
        return []
    import pool_draws  # Heavy, and only an unpriced job needs it.
    return pool_draws.draws(runs, now, COST_WINDOW.total_seconds() / 3600.0)


def chain_funding(ledger, pools, history, measurements, inputs, now):
    """The reservations and stranded-supply breaches of every coordinator
    chain with queued dependent jobs (Main 392-393, 400;
    formal/admission_chain_reference.tla), read now: each level's seat from
    its live session state (Main's is the claude provider), its tokens per
    job from the measure producer (`funding.chain`), priced at its seat
    pools' fitted rates; the demand
    from the deferred worker launches of each chain's leaf coordinator;
    the workers' supply in jobs from their joint pools before the
    earliest reset of a paying seat. Chains are funded one after another
    against the quota the earlier ones left, in the order the deferred sweep
    starts their first launches (launcher class, then oldest). Unknown inputs reserve
    nothing (admission_chain.fund); the reason says which input."""
    try:
        with open(inputs["efforts"], encoding="utf-8") as stream:
            roster = stream.read()
    except OSError:
        return []
    tree = admission_chain.dispatch_tree(roster)
    numbers = tell.foremen(roster)
    measurements = measurements if isinstance(measurements, dict) else {}
    funding_body = measurements.get("funding")
    funding_body = funding_body if isinstance(funding_body, dict) else {}
    costs_of = funding_body.get("chain") or {}
    rates = {name: row.get("points_per_read") for name, row in
             (measurements.get("rates") or {}).items()
             if isinstance(row, dict)}
    for pool in pools:
        if pool.get("window_seconds") == 0:
            # A zero-window seat (a local slot pool) holds no points.
            rates[pool["name"]] = 0
    latest = {}
    for pool in pools:
        rows = [row for row in pool_readings(history, pool["name"])
                if parse_time(row["when"]) <= now]
        if (rows and rows[-1].get("resets")
                and now - parse_time(rows[-1]["when"]) <= STALE
                and parse_time(rows[-1]["resets"]) > now):
            latest[pool["name"]] = rows[-1]
    remaining = {name: max(0.0, pool_target(pool, row["resets"], now)
                           - row["used_pct"] - ledger.reserved(name))
                 for pool in pools for name, row in latest.items()
                 if pool["name"] == name}
    demand = {}
    order = {}
    for record in deferred_launch.load(inputs["deferred"]):
        state = (record.get("env") or {}).get("DCFS_DISPATCHER_STATE")
        model = (flag_values(record["argv"], ("--model",)) or [None])[-1]
        leaf = (tell.coordinator_name(state, inputs["efforts"])
                if isinstance(state, str) else None)
        if leaf and model:
            key = (leaf, model)
            demand[key] = demand.get(key, 0) + 1
            first = (deferred_launch.launcher_class(record), record["since"])
            order[key] = min(order.get(key, first), first)

    def names(model):
        return [pool["name"] for pool in pools_of(model, pools)]

    bodies = []
    for (leaf, model), count in sorted(
            demand.items(), key=lambda item: (order[item[0]], item[0])):
        try:
            owners = admission_chain.chain(leaf, tree)
        except ValueError as error:
            bodies.append({"leaf": leaf, "model": model, "reservations": [],
                           "breaches": [], "uncertain": [
                               {"owner": leaf, "reason": str(error),
                                "chain": [leaf]}]})
            continue
        levels, resets = [], []
        for name in owners:
            if name == admission_chain.MAIN:
                # Main's seat is Max, the claude provider (Main 400).
                seat = {"pools": sorted(names("claude")),
                        "backend": "claude"}
            elif name in numbers:
                seat = admission_chain.seat(os.path.join(
                    inputs["sessions"],
                    "foreman-%d.session.json" % numbers[name]), names)
            else:
                seat = None
            tokens = (costs_of.get(name) or {}).get("tokens_per_job")
            price = (admission_chain.points_per_job(
                tokens, seat["pools"], rates) if seat else None)
            levels.append({"owner": name, "points_per_job": price,
                           "seat": seat})
            for pool, points in (price or {}).items():
                if points > 0 and pool in latest:
                    resets.append(parse_time(latest[pool]["resets"]))
        samples = [row for row in funding_body.get("samples") or []
                   if isinstance(row, dict) and row.get("model") == model]
        costs = {}
        for row in samples:
            for pool, points in (row.get("worker_costs") or {}).items():
                costs[pool] = max(costs.get(pool, 0), points)
        service = max((row.get("worker_service_seconds") or 0
                       for row in samples), default=None)
        leaf_jobs = None
        why = ("no paying seat with a fresh reset" if not resets
               else "no measured worker cost for " + model)
        if resets and samples:
            supply = dependencies.joint_supply(
                pools_of(model, pools), history, costs, now, min(resets),
                service, stale_after=STALE,
                held={pool["name"]: ledger.reserved(pool["name"])
                      for pool in pools})
            leaf_jobs = supply["units"]
            why = supply.get("reason")
        body = admission_chain.fund(levels, remaining, leaf_jobs, count,
                                    leaf_costs=costs)
        for row in body["uncertain"]:
            if row["reason"] == "unknown dependent supply" and why:
                row["reason"] += ": " + why
        body.update({"leaf": leaf, "model": model, "demand": count})
        for row in body["reservations"]:
            remaining[row["pool"]] = max(
                0.0, remaining[row["pool"]] - row["points"])
        for breach in body["breaches"]:
            breach["window_end"] = latest[breach["pool"]]["resets"]
        bodies.append(body)
    return bodies


def reserved_decision(ledger, pools, history, job, running, queued, now,
                      key, owner, provider, supplied_bound):
    """Check and reserve every charged pool in the caller's one transaction.

    Main 376: use an explicit envelope, then the measured pool/kind maximum.
    Missing both is reported as cost unbounded, not an admission refusal.
    """
    ledger.reconcile(now)
    charges = {}
    bounds = {}
    sources = {}
    job_kind = job.get("job_kind", "job")
    for pool in pools:
        name = pool["name"]
        rows = [row for row in pool_readings(history, name)
                if parse_time(row["when"]) <= now]
        latest = rows[-1] if rows else None
        window_seconds = pool.get("window_seconds")
        if window_seconds is not None and not admission_reservations.points(
                window_seconds):
            raise ValueError("invalid window length for " + name)
        if (latest and latest.get("resets") and window_seconds != 0
                and parse_time(latest["resets"]) <= now):
            raise ValueError("expired quota window for " + name)
        if pool.get("kind") not in PACED_KINDS and not (
                pool.get("meter") or (latest and latest.get("resets"))):
            continue
        if latest and latest.get("resets"):
            ledger.observe(name, latest)
        bound = (supplied_bound if supplied_bound is not None
                 else pool.get("job_cost_bound_points"))
        if bound is not None and not admission_reservations.points(bound):
            raise ValueError("invalid whole-job cost envelope for " + name)
        if bound is None:
            # A retry of the same work keeps its first cost, even when the
            # measurement has moved since (Hamming 402).
            existing = ledger.existing_cost(key, name, owner, provider)
            sample = admission_reservations.measured_maximum(
                job.get("cost_measurements"), name, job_kind, now)
            if existing is not None:
                bound = existing["points"]
                sources[name] = existing
            elif sample is not None:
                bound = sample["points"]
                sources[name] = dict(sample, kind="measured maximum")
        else:
            sources[name] = {
                "kind": "explicit envelope", "points": bound,
                "job_kind": job_kind,
                "source": ("--cost-bound-points" if supplied_bound is not None
                           else "pool job_cost_bound_points"),
            }
        bounds[name] = bound
        if latest and latest.get("resets") and bound is not None:
            end = (now.isoformat() if window_seconds == 0
                   else latest["resets"])
            if bound > 0 and admission_reservations.instant(end) > now:
                charges[name] = {"points": bound, "window_end": end}
    ledger.reconcile(now, job.get("cost_measurements"))
    ledger.check_identity(key, owner, provider, charges)
    # Quota a coordinator chain needs to dispatch its queued dependent jobs
    # is held from other work; the reserving seat itself may spend it.
    held, holders = {}, {}
    if job.get("chain_inputs"):
        for body in chain_funding(ledger, job["chain_inputs"]["pools"], history,
                                  job.get("cost_measurements"),
                                  job["chain_inputs"], now):
            for row in body["reservations"]:
                if row["owner"] != job.get("seat_owner"):
                    held[row["pool"]] = held.get(row["pool"], 0) + row["points"]
                    holders.setdefault(row["pool"], set()).add(row["owner"])
            for breach in body["breaches"]:
                ledger.stranded(dict(breach, leaf=body["leaf"],
                                     model=body["model"]), now)
            for row in body["uncertain"]:
                ledger.funding_unknown(row, body["leaf"], body["model"], now)
    priced = dict(job, cost_bounds=bounds, reserved_points={
        pool["name"]: ledger.reserved(pool["name"], excluding=key)
        for pool in pools})
    for pool in pools:
        decision = admit(pool, history, priced, running, queued, now)
        if not decision.admitted:
            return decision
        name = pool["name"]
        if name in bounds:
            rows = [row for row in pool_readings(history, name)
                    if parse_time(row["when"]) <= now]
            if not rows or not rows[-1].get("resets"):
                raise ValueError("no quota window for " + name)
            latest = rows[-1]
            if now - parse_time(latest["when"]) > STALE:
                raise ValueError("no fresh quota meter for " + name)
            used = (latest["used_pct"] + priced["reserved_points"][name]
                    + held.get(name, 0))
            ceiling = pool_target(pool, latest["resets"], now)
            if ((bounds[name] is None and used >= ceiling)
                    or used + (bounds[name] or 0.0) > ceiling):
                because = ("" if name not in holders else
                           " (%g held for the dependent jobs of %s)" % (
                               held[name], ", ".join(sorted(holders[name]))))
                return Decision(
                    False, name + " shared reservations leave no fitting "
                    "headroom at ceiling" + because)
    for name, bound in bounds.items():
        if bound is None:
            reason = (job.get("measurement_note")
                      or "no measured pool/job-kind maximum")
            ledger.cost_unbounded(
                key, name, owner, provider, job_kind, now, reason)
    ledger.reserve(key, owner, provider, charges, now, sources)
    return Decision(True, "admitted")


def reservation_report(path, now, stdout, stderr):
    try:
        with admission_reservations.transaction(path) as ledger:
            ledger.reconcile(now)
            report = ledger.report(now)
        print(json.dumps(report, allow_nan=False, sort_keys=True), file=stdout)
        return 0
    except (OSError, ValueError, KeyError, TypeError) as error:
        print("admission: reservation report gave no answer (%s)" %
              type(error).__name__, file=stderr)
        return NOT_CAPACITY


# The exit of a refusal that is not a pool being full: a file that cannot be
# read, a poisoned ledger, an api/ model of no pool. foreman.py defers a
# launch on exit 1 (capacity) and refuses it on this one.
NOT_CAPACITY = 3


def main(argv, stdout=sys.stdout, stderr=sys.stderr):
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = parser.add_subparsers(dest="command", required=True)
    check = sub.add_parser("check", help="may this job start now")
    which = check.add_mutually_exclusive_group(required=True)
    which.add_argument("--pool", help="the pool to judge the job by")
    which.add_argument("--model", help="the job's model; its provider's "
                       "pools judge it")
    check.add_argument("--priority", type=int, required=True)
    check.add_argument("--cost-rate", type=float, default=None,
                       help="the job's expected points an hour (default: "
                       "estimated from the runs of the last day, "
                       "cost_estimate)")
    check.add_argument("--runs", default=DEFAULT_RUNS,
                       help="the foreman runs directory the estimate is "
                       "measured over (pool_draws)")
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
    check.add_argument("--turn", choices=("cold", "warm"), default=None,
                       help="the job is a coordinator's turn: warm inside "
                       "its cache lease (it skips the burn check, never the "
                       "ceiling), cold otherwise (costed as a resume that "
                       "writes its prefix again)")
    check.add_argument("--deciding", action="store_true",
                       help="the job is a deciding review")
    check.add_argument("--coordinator", default=None, metavar="NAME",
                       help="fallback priority from the coordinator class; "
                       "never a budget share or admission exemption")
    check.add_argument("--classes", default=DEFAULT_CLASSES)
    check.add_argument("--api-ledger", default=api_credit.LEDGER,
                       help="the Anthropic API credit ledger whose poison "
                        "marker bars api/ jobs")
    check.add_argument("--cost-bound-points", type=float, default=None,
                       help="whole-job envelope per pool; otherwise "
                       "use its job_cost_bound_points config, never a rate "
                        "estimate")
    check.add_argument("--job-kind", default=None,
                       help="work kind for cost samples; defaults to job or "
                       "turn/cold or turn/warm, not a coordinator identity")
    check.add_argument("--cost-measurements", default=None,
                       help="cited whole-job samples; "
                       "no implicit external read")
    check.add_argument("--reservation-id", default=None,
                       help="stable id for idempotent retries of the same work")
    check.add_argument("--reservation-owner", default=None)
    check.add_argument("--work-priority", type=int, default=None)
    check.add_argument("--work-expiry", default=None)
    check.add_argument("--service-seconds", type=float, default=None,
                       help="service envelope for before-expiry scheduling")
    check.add_argument("--work-claims", default="[]",
                       help="prerequisite priority/expiry claims")
    check.add_argument("--queued-from-sessions", default=None, metavar="DIR",
                       help="the coordinator sessions whose inboxes hold "
                       "waiting turns: queued work, priced by "
                       "--cost-measurements")
    check.add_argument("--session-state", default=None, metavar="STATE",
                       help="the session this check is a turn of, which is "
                       "not queued work against itself")
    check.add_argument("--chain-from", default=None, metavar="DIR",
                       help="the coordinator sessions whose live seats fund "
                       "the chains of queued dependent jobs (Main 393)")
    check.add_argument("--efforts", default=tell.DEFAULT_EFFORTS,
                       help="the efforts roster: the dispatch tree")
    check.add_argument("--deferred-launches",
                       default=deferred_launch.DEFAULT_DIR,
                       help="the queued worker launches: chain demand")
    complete = sub.add_parser("reservation-complete")
    complete.add_argument("--reservation-id", required=True)
    complete.add_argument("--now", default=None)
    for command in (check, sub.add_parser("reservation-report"), complete):
        command.add_argument("--reservations", default=DEFAULT_RESERVATIONS,
                             help="one shared window reservation ledger")
    report = sub.choices["reservation-report"]
    report.add_argument("--now", default=None)
    measure = sub.add_parser(
        "measure", help="write the cost measurements of the logged turns")
    measure.add_argument("--sessions", default=DEFAULT_SESSIONS,
                         help="the coordinator sessions and their turn logs")
    measure.add_argument("--main-transcripts", default=None,
                         help="Main's Claude Code session transcripts "
                         "(admission_funding.main_transcripts); none "
                         "leaves Main's cost per job unknown")
    measure.add_argument("--runs", default=DEFAULT_RUNS,
                         help="worker usage linked to stamped funding episodes")
    measure.add_argument("--pools", default=os.environ.get(
        "DCFS_POOLS", DEFAULT_POOLS))
    measure.add_argument("--history", default=DEFAULT_HISTORY)
    measure.add_argument("--out", default=DEFAULT_MEASUREMENTS)
    measure.add_argument("--coverage-measurements", default=DEFAULT_COVERAGE,
                         help="cited pool-specific lag calibrations, "
                         "not cost fits")
    measure.add_argument("--now", default=None)
    args = parser.parse_args(argv)
    if args.command == "reservation-complete":
        now = (parse_time(args.now) if args.now
               else datetime.datetime.now(datetime.timezone.utc))
        try:
            path = expand(args.reservations)
            with admission_reservations.transaction(path) as ledger:
                ledger.complete(args.reservation_id, now)
        except (OSError, ValueError, KeyError, TypeError) as error:
            print("admission: completion not recorded (%s)" %
                  type(error).__name__,
                  file=stderr)
            return NOT_CAPACITY
        return 0
    if args.command == "reservation-report":
        now = (parse_time(args.now) if args.now
               else datetime.datetime.now(datetime.timezone.utc))
        return reservation_report(
            expand(args.reservations), now, stdout, stderr)
    if args.command == "measure":
        now = (parse_time(args.now) if args.now
               else datetime.datetime.now(datetime.timezone.utc))
        try:
            pools = read_pools(args.pools)
            history = read_history(args.history)
            logs = turn_logs(expand(args.sessions), pools, now)
            workers, worker_logs, worker_issues = funding.read_workers(
                expand(args.runs), lambda model: pools_of(model, pools),
                now - MEASURE_SPAN, now)
            body = admission_reservations.measure(
                history, logs, now, rate_logs=worker_logs)
            episodes, episode_issues = funding.read_episodes(
                expand(args.sessions), lambda model: pools_of(model, pools),
                now - MEASURE_SPAN, now)
            strict_logs = funding.rate_logs(episodes)
            for pool, labels in worker_logs.items():
                strict_logs.setdefault(pool, {}).update(labels)
            funding_rates = admission_reservations.measure(
                history, {}, now, rate_logs=strict_logs)["rates"]
            calibration = dict(funding_rates)
            for pool in pools:
                if pool.get("window_seconds") == 0:
                    funding_rates[pool["name"]] = {
                        "points_per_read": 0, "source": "zero-window service; "
                        "funding unit is a completed worker session, "
                        "not points"}
            body["funding"] = funding.measure(
                episodes, workers, funding_rates, now,
                issues=worker_issues + episode_issues)
            body["funding"]["calibration"] = calibration
            # Tokens per dependent job per coordinator seat (Main 392-393),
            # named by the roster for the session that paid, not by the
            # coordinator a turn ran as; priced at the live seat at a check.
            turns = [{"id": episode["id"], "reads": episode["reads"],
                      "owner": (tell.coordinator_name(episode["state"])
                                or episode["owner"]),
                      "origins": episode["origins"],
                      "source": episode["source"]} for episode in episodes]
            # Main 400: Main, every chain's root, pays from its own session
            # transcripts; unreadable or absent, its cost stays unknown.
            if args.main_transcripts:
                main_reads = funding.read_main(
                    expand(args.main_transcripts), now - MEASURE_SPAN, now)
                if main_reads["reads"] is not None:
                    turns.append({
                        "id": admission_chain.session_turn(
                            admission_chain.MAIN),
                        "owner": admission_chain.MAIN,
                        "reads": main_reads["reads"], "origins": [],
                        "source": main_reads["source"]})
                else:
                    body["funding"].setdefault("uncertain", []).append(
                        {"owner": admission_chain.MAIN,
                         "reason": main_reads["reason"]})
            body["funding"]["chain"] = admission_chain.tokens_per_job(
                turns, funding.read_jobs(expand(args.runs),
                                         now - MEASURE_SPAN))
            body["funding"]["sources"] = {
                "history": expand(args.history),
                "sessions": expand(args.sessions),
                "runs": expand(args.runs), "read_at": now.isoformat(),
                "main_transcripts": (expand(args.main_transcripts)
                                     if args.main_transcripts else None),
                "rate_calibration": "funding.calibration.*.interval_sources"}
            # A cost fit does not establish meter coverage. Keep separately
            # cited calibrations across refreshes, but never invent one from
            # a points-per-read sample (Main 374, F949).
            try:
                previous = read_json(args.out, "previous measurements")
            except InputError:
                previous = None
            calibrated = read_json(args.coverage_measurements, "meter coverage")
            coverage = {}
            for pool in pools:
                name = pool["name"]
                evidence = (admission_reservations.measured_coverage(
                    previous, name, now)
                    or admission_reservations.measured_coverage(
                        calibrated, name, now))
                if evidence is not None:
                    coverage[name] = evidence
            if coverage:
                body["coverage"] = coverage
            admission_reservations.write(expand(args.out), body)
        except (OSError, ValueError, InputError) as error:
            print("admission: no measurements written (%s: %s)"
                  % (type(error).__name__, error), file=stderr)
            return 1
        return 0
    try:
        pools = read_pools(args.pools)
        history = read_history(args.history)
        queued = json.loads(args.queued)
        cls = (class_of(args.coordinator, read_classes(args.classes))
               if args.coordinator else None)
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
        return NOT_CAPACITY
    now = (parse_time(args.now) if args.now
           else datetime.datetime.now(datetime.timezone.utc))
    job = {"priority": args.priority, "cost_rate": args.cost_rate,
           "queued_at": args.queued_at, "deciding": args.deciding,
           "turn": args.turn, "class": cls,
            "coordinator": args.coordinator}
    job["work_priority"] = args.work_priority
    job["expires_at"] = args.work_expiry
    job["service_seconds"] = args.service_seconds
    job["work_claims"] = admission_policy.read_claims(args.work_claims)
    job["job_kind"] = args.job_kind or (
        "turn/" + args.turn if args.turn else "job")
    if args.cost_measurements:
        try:
            job["cost_measurements"] = read_json(
                args.cost_measurements, "cost measurements")
        except InputError as error:
            job["measurement_note"] = (
                "cost measurements unavailable: " + str(error))
    if args.queued_from_sessions:
        queued += [dict(item, priority=item["work_priority"])
                   for item in admission_policy.queued_turns(
                       expand(args.queued_from_sessions),
                       lambda model: pools_of(model, pools),
                       job.get("cost_measurements"), now,
                       priority_class.state_class,
                       exclude=args.session_state)]
    if args.chain_from:
        job["chain_inputs"] = {"pools": pools,
                               "sessions": expand(args.chain_from),
                               "efforts": expand(args.efforts),
                               "deferred": expand(args.deferred_launches)}
        job["seat_owner"] = (tell.coordinator_name(
            args.session_state, job["chain_inputs"]["efforts"])
            if args.session_state else None)
    if args.cost_rate is None:
        job["draws"] = read_draws(expand(args.runs), now)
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
            return NOT_CAPACITY
        if why:
            print("admission: %s" % why, file=stderr)
            return 1
        why = ledger_refusal(args.model, expand(args.api_ledger))
        if not why and provider_of(args.model) == API_PROVIDER and not (
                pools_of(args.model, pools)):
            why = ("%s matches no pool, so nothing paces it: refused"
                   % args.model)
        if why:
            print("admission: %s" % why, file=stderr)
            return NOT_CAPACITY
        selected = pools_of(args.model, pools)
        label = args.model
    else:
        pool = next((p for p in pools if p.get("name") == args.pool), None)
        if pool is None:
            print("admission: no pool named %s, which is no answer: refused"
                  % args.pool, file=stderr)
            return NOT_CAPACITY
        if API_PROVIDER in [name.lower()
                            for name in pool.get("providers", ())]:
            why = ledger_refusal(API_PROVIDER + "/", expand(args.api_ledger))
            if why:
                print("admission: %s" % why, file=stderr)
                return NOT_CAPACITY
        selected = [pool]
        label = args.pool
    key = args.reservation_id or str(uuid.uuid4())
    job["id"] = key
    owner = args.reservation_owner or args.coordinator or label
    provider = (provider_of(args.model) if args.model else
                "/".join(pool.get("providers", ()))
                or pool.get("meter") or label)
    try:
        path = expand(args.reservations)
        if path is None:
            raise ValueError("no reservation ledger path")
        with admission_reservations.transaction(path) as ledger:
            # A contended lock may span a reset. Explicit --now is a replay
            # input; live checks sample time after obtaining the lock.
            locked_now = (now if args.now else datetime.datetime.now(
                datetime.timezone.utc))
            decision = reserved_decision(
                ledger, selected, history, job, running, queued, locked_now,
                key, owner, provider, args.cost_bound_points)
    except (OSError, ValueError, KeyError, TypeError) as error:
        print("admission: reservation accounting gave no answer (%s: %s): "
              "refused" % (type(error).__name__, error), file=stderr)
        return NOT_CAPACITY
    if not decision.admitted:
        print("admission: %s" % decision.reason, file=stderr)
        return 1
    print("admitted: %s" % label, file=stdout)
    print("reservation: %s" % key, file=stdout)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
