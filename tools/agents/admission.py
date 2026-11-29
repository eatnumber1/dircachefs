# SPDX-License-Identifier: MIT
"""Whether a foreman job may start now (F430, F494, F941).

    admission.py check (--pool NAME | --model MODEL ...) --priority N
        [--turn cold|warm] [--queued-at WHEN]
        [--running PROVIDER_OR_MODEL ...]
        [--running-from-proc ROOT [--exclude-pid PID ...]] [--queued JSON]
        [--pools FILE] [--history FILE] [--now WHEN] [--availability FILE]
        [--chains FILE] [--deciding] [--api-ledger FILE]
        [--coordinator NAME [--classes FILE]] [--dispatching-turn KEY]
        [--cost-bound-points P] [--reservations FILE]
        [--reservation-id ID] [--reservation-owner OWNER]
        [--join-set [--launch JSON]]
        [--job-kind KIND] [--cost-measurements FILE]
        [--work-priority N] [--work-expiry WHEN] [--service-seconds S]
        [--work-claims JSON] [--queued-from-sessions DIR]
        [--session-state STATE] [--chain-from DIR [--efforts FILE]
        [--deferred-launches DIR]]
    admission.py reservation-report [--reservations FILE] [--now WHEN]
    admission.py reservation-complete --reservation-id ID
        [--reservations FILE] [--now WHEN]
    admission.py reservation-failed --reservation-id ID
        [--reservation-id ID ...] [--reservations FILE] [--now WHEN]
    admission.py reservation-hold --reservation-id ID
        [--reservations FILE] [--now WHEN] [--running-from-proc ROOT]
    admission.py decide [--event reading|run-end|cancel|start-failed|
        reset-token|request] [--reservations FILE] [--now WHEN]
        [--reservation-id ID] [--running-from-proc ROOT]
    admission.py waiting [--reservations FILE] [--now WHEN]
        [--running-from-proc ROOT]
    admission.py cancel ID [--reservations FILE] [--now WHEN]
        [--running-from-proc ROOT]
    admission.py measure [--sessions DIR] [--main-transcripts DIR]
        [--runs DIR] [--pools FILE] [--history FILE] [--out FILE]
        [--coverage-measurements FILE] [--now WHEN]

With --model, a live model_chain mark on the model's provider, on the model
or on its variant refuses the job, named or picked; the provider's
`@non-deciding` mark refuses it unless --deciding. An `api/MODEL` job is
refused on a poisoned --api-ledger and when no pool paces it.

A job of several models (--model repeated, such as a worker's model and a
review's) is one entry and one reservation: each model is judged as
above, every model's no-answer refusal before any model's mark, and the job
draws every pool any of them draws, priced on a pool at the sum of its
models' bounds there (formal/admission_waiting_set.tla, CostOf), except
that --cost-bound-points is the whole job's bound, charged once on every
pool. A model named twice is one model. It prints an `admitted:` line per
model.

Exit 0 and "admitted" when the job may start; exit 1 and the reason on
stderr when not. Nothing running is ever stopped: the check is made at
dispatch only.

cancel ID removes the waiting entry ID, or its open reservation when no
process or the caller holds it, and exits 0; it exits 1, saying the entry
is gone, when there is neither, 4 when another process holds the
reservation, which that process starts, and 5 when a decision reserved the
entry and the reservation has gone since: a failed start, its holder's
end or completion (formal/admission_join_withdraw.tla, Variant
"tombstone"). The caller, the holder it may remove, is its parent
process, read under --running-from-proc; a caller that has gone holds
nothing.

reservation-hold makes the caller, its parent process as for cancel, the
holder of the open reservation ID and exits 0; it exits 1, saying so, when
ID is completed or gone (formal/admission_holder_release.tla:Stamp).

Main 370/379: otherwise-fit work starts unless a checked preferred-work
schedule demonstrates quota or single-slot service displacement before expiry.
Burn, pace, class shares and queue age do not prove that displacement.
Coordinator classes remain fallback ranks; structured work claims carry
priority and expiry through prerequisites. No running turn is preempted.
Physical ceilings (including russ's configured reserve), freshness, marks and
concurrency checks remain. See admission_policy.py and README.md, "admission".

F976 paced a pool with a window of a week or more (pace_refusal), on top of
the ceiling and the holds, until quota planning (F971) landed. The tracked
setting pace_week_pools (config/admission.toml) switches it (russ turned it
back on 2026-11-16: "Do it. Re-enable pacing"; 2026-11-17: "Once I use the
reset I want the protections re-enabled");
docs/rules/process/pace-week-pools-until-planning.md says what F985 does on
its date.
The API credit, a promotional grant, is paced on its own line from its last
reading to its target by its expiry (credit_pace_refusal, F1152), whatever
that switch says.

Metered admission reserves an explicit whole-job envelope under the shared
lock, or the measured maximum for the pool and job kind. With neither,
otherwise-fit work is admitted uncharged and records a cost-unbounded event
(Main 376, 378), never a fictional zero envelope or a median-rate price.
A charge is held until its reset unless its job completes; newer meters
alone do not release it (Main 374). A completed charge is released at a
same-window meter reading its pool's lag after completion: the cited
measured lag, else an assumed hour (F983, Main 491;
`admission_reservations.UNMEASURED_LAG_SECONDS`). window_seconds = 0
retains no charge. The report shows the meter observations, conservative
accounted points and hold events. The online witness uses supplied pinned
commitments, not a global route planner.
"""

import argparse
import collections
import copy
import datetime
import io
import json
import os
import subprocess
import sys
import tomllib
import uuid

# python3 -I does not put the script's directory on sys.path.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import admission_chain  # noqa: E402
import admission_dependencies as dependencies  # noqa: E402
import admission_funding as funding  # noqa: E402
import admission_policy  # noqa: E402
import admission_reservations  # noqa: E402
import api_credit  # noqa: E402
import api_route  # noqa: E402
import deferred_launch  # noqa: E402
import followups  # noqa: E402
import model_chain  # noqa: E402
import pick_cost  # noqa: E402
import priority_class  # noqa: E402
import tell  # noqa: E402

DEFAULT_POOLS = "~/.config/dcfs/pools.toml"
DEFAULT_CLASSES = priority_class.DEFAULT_CLASSES
class_of = priority_class.class_of
DEFAULT_RUNS = "~/.cache/dcfs/foreman-runs"
DEFAULT_HISTORY = "~/.cache/dcfs-dashboard/pools_history.json"
DEFAULT_RESERVATIONS = "~/.cache/dcfs/" + admission_reservations.FILE_NAME
DEFAULT_SESSIONS = "~/.cache/dcfs"
# One line per decision of check and of the waiting set (record_decision).
DEFAULT_DECISIONS = "~/.cache/dcfs/admission_decisions.jsonl"
DEFAULT_MEASUREMENTS = "~/.cache/dcfs-dashboard/cost_measurements.json"
DEFAULT_COVERAGE = os.path.join(os.path.dirname(__file__), "config",
                                "meter_coverage.json")
# F971: the tracked settings, whose pace_week_pools switches pacing
# (pace_refusal); SETTINGS is the file read, which a test may replace.
TRACKED_SETTINGS = os.path.join(os.path.dirname(__file__), "config",
                                "admission.toml")
SETTINGS = TRACKED_SETTINGS
# F998: the follow-up rows an outage claim names; a row whose status is open
# makes its claimed work an outage's, read from the tip of main's branch
# (row_line) by the checkout whose tools run.
TOOLS = os.path.dirname(os.path.abspath(__file__))
# An outage's work is held only by the pool itself, not the reserve ramp.
OUTAGE_CEILING = 100.0
# The turn-log span measure reads: the pools' longest window, a week.
MEASURE_SPAN = datetime.timedelta(days=7)
# Where `measure` last stopped in each of Main's transcripts (Main 469),
# beside its --out.
MAIN_OFFSETS = "main_transcript_offsets.json"
# Beside the measurements too: each coordinator turn log's saved offset and
# the events before it (F1000), one file per log.
TURN_LOG_OFFSETS = "turn_log_offsets"
TURN_KIND_PREFIX = admission_reservations.TURN_KIND_PREFIX
# The job_kind of a job that names none and is not a turn.
DEFAULT_JOB_KIND = "job"
PACED_KINDS = ("weekly", "monthly", "daily")
DEFAULT_TARGET = 95
# The names the claude backend takes besides claude-* ids (model_chain.py,
# CLAUDE_MODEL_ALIASES).
CLAUDE_ALIASES = model_chain.CLAUDE_MODEL_ALIASES
# A weekly pool's length, over which a reserve shrinks to nothing.
WEEK_HOURS = 168.0
# F976: the kinds paced to a line, the pools with a window of a week or
# more; a five-hour (session) or daily window only caps. Their windows'
# lengths when a pool gives neither period_hours nor window_days.
PACED_LINE_KINDS = {"weekly": WEEK_HOURS, "monthly": 30 * 24.0}
# A reading older than this says nothing of the pool now.
STALE = datetime.timedelta(days=1)
# The length of a pool's window by its kind, where a pool sets no
# window_seconds: a session is a five-hour window (Claude, Gemini, agy, Go,
# MiniMax). A monthly window varies, so it has none.
KIND_WINDOWS = {"session": datetime.timedelta(hours=5),
                "daily": datetime.timedelta(days=1),
                "weekly": datetime.timedelta(hours=WEEK_HOURS)}
# The (meter, window) begun by a request, which new_window_readings reads
# at zero while unbegun (F1242): only Go's five-hour window
# (docs/plan/notes/f1242-unbegun-window.md, "The meters"). F1243 keys this
# on a reading with a null reset and deletes both sets.
LAZY_WINDOWS = frozenset({("opencode_go", "fiveHour")})
# Their meters, which report such a window not begun without a reset, of
# which the dashboard records no row: its absence is no sign the meter
# stopped reporting it, so retired_pools retires none of their pools (F966).
UNRECORDED_UNSTARTED_METERS = frozenset(meter for meter, _ in LAZY_WINDOWS)

Decision = collections.namedtuple("Decision", "admitted reason")
# A running foreman that carries a --reservation-id: its route-qualified
# model entries (job_entries) and whether it is a screen (is_screen).
StartedJob = collections.namedtuple("StartedJob", "entries screen")


def parse_time(text):
    """A UTC time from the meters' `2026-11-04T12:00:00Z`.

    Raises ValueError when `text` is not a time that names its timezone
    (admission_reservations.instant), so no reading depends on the host's.
    """
    if not isinstance(text, str):
        raise ValueError("not a time: %r" % (text,))
    return admission_reservations.instant(text).astimezone(
        datetime.timezone.utc)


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


API_PROVIDER = model_chain.API_ROUTE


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


# The --parent that screen_driver.py gives every foreman of Knuth's screens
# (foreman_launcher, chain_launcher): the screens' row.
SCREEN_PARENT = "F158"


def is_screen(argv):
    """Whether foreman's `argv` is a unit of Knuth's screens: its last
    --parent, as argparse reads it, is SCREEN_PARENT."""
    return model_chain.flag_values(argv, ("--parent",))[-1:] == [SCREEN_PARENT]


def running_models(proc_root, exclude, started=None, holders=None):
    """The model entries of each foreman running in `proc_root`.

    One list of route-qualified model entries (job_entries) per process in
    `proc_root` (/proc) whose pid is not in `exclude`: a python running
    foreman.py. A process is one job, whatever its models. Counted from
    /proc, which lags no refresh. With `started`, a dict, each
    --reservation-id of such a process maps to its StartedJob; with
    `holders`, a dict, the process's
    (pid, start time) does, which names the reservation a join admitted
    at once, or a check with --hold-slot, whose foreman runs with no
    --reservation-id (admission_reservations.process_holder).

    Every count of running foremen reads these processes only through
    those reservations (set_slots, reserved_running; F1241, F1260).
    """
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
            # One object per process: set_slots counts a process once,
            # however many of its reservations match it.
            run = StartedJob(entries, is_screen(argv))
            if started is not None:
                for key in model_chain.flag_values(argv, ("--reservation-id",)):
                    started[key] = run
            if holders is not None:
                try:
                    begun = admission_reservations.process_start_time(
                        int(pid), proc_root)
                except ValueError:
                    # A stat with no start time in field 22, malformed or
                    # cut short: the process is unmatched, so its
                    # reservation keeps its own slot, which counts the
                    # job once.
                    begun = None
                if begun is not None:
                    holders[admission_reservations.holder_identity(
                        {"pid": int(pid), "start_time": begun})] = run
    return jobs


def reserved_running(reservations, proc_root, exclude):
    """The models of each foreman an open reservation started.

    One list of model entries per process in `proc_root`
    (running_models) whose pid is not in `exclude` and that carries the
    --reservation-id of an open reservation of `reservations` (the ledger
    body's) or is its holder (admission_reservations.holder_identity):
    the processes concurrency_refusal counts. A foreman that holds and
    carries no open reservation, one not yet admitted or deferring, is
    not listed (formal/admission_one_slot.tla, F1260). An entry or a
    holder that is not an object starts nothing.
    """
    started, holders = {}, {}
    running_models(proc_root, exclude, started=started, holders=holders)
    runs, seen = [], set()
    for key, reservation in reservations.items():
        if (not isinstance(reservation, dict)
                or reservation.get("completed_at")):
            continue
        run = started.get(key) or holders.get(
            admission_reservations.holder_identity(
                reservation.get("holder")))
        if run and id(run) not in seen:
            seen.add(id(run))
            runs.append(list(run.entries))
    return runs


choose_backend = model_chain.choose_backend


def backend_entry(backend, model):
    """`model` as the entry of `backend`'s route."""
    return ({"claude": "max/", "agy": "agy/"}.get(backend, "")
            + model.strip().split("[")[0])


def job_entries(argv):
    """The model_chain entries of the foreman run `argv`, as foreman.py
    resolves its backends: the worker's, and unless the run is --single or
    --read-only the review's (the backend defaults to agy; the model to
    haiku for claude, else the worker's, and an agy review of a worker that
    is not agy's has none, which foreman refuses). Slice at `--` here too:
    the --single and --read-only checks read argv directly, not flag_values.
    An empty or whitespace-only review model returns no entries when the
    run requires a review.
    """
    head, _ = model_chain.head_and_rest(argv)
    values = {name: (model_chain.flag_values(head, (name,)) or [None])[-1]
              for name in ("--model", "--backend", "--review-model",
                           "--review-backend")}
    model = values["--model"]
    if not model or not model.strip():
        return []
    backend = choose_backend(values["--backend"] or "auto", model)
    entries = [backend_entry(backend, model)]
    if "--single" in head or "--read-only" in head:
        return entries
    review_backend = values["--review-backend"] or "agy"
    review_model = values["--review-model"]
    # flag_values omits empty values; a typed empty review is not a default.
    if review_model is None and model_chain.flag_present_empty(
            head, ("--review-model",)):
        return []
    if review_model is not None:
        review_model = review_model.strip()
        if not review_model:
            return []
    if not review_model:
        if review_backend == "claude":
            review_model = "haiku"
        elif review_backend == "opencode" or backend == "agy":
            review_model = model
    if review_model:
        entries.append(backend_entry(review_backend, review_model))
    return entries


def pool_target(pool, resets, now):
    """The percent `pool` may reach now: its `target` (default 95) less its
    `reserve`, in points, scaled by the share of the period left until its
    last `ramp_hours` (default 0) before the reset; within those hours,
    `ramp_target` (default the target). The reserve is whole at the start of
    the period and gone when the ramp starts. The Claude week ramps to 99 in
    its last 24 hours (russ, 2026-10-18: "ramp up spend on Thursday"; the
    24 hours and the 99 are Main's reading, Main 411 and F958;
    docs/rules/process/pace-claude-quota.md)."""
    target = pool.get("target", DEFAULT_TARGET)
    reserve = pool.get("reserve", 0)
    ramp = pool.get("ramp_hours", 0)
    hours = (parse_time(resets) - now).total_seconds() / 3600.0
    if ramp and hours <= ramp:
        return pool.get("ramp_target", target)
    span = pool.get("period_hours", WEEK_HOURS) - ramp
    # A ramp as long as the period leaves no time to shrink the reserve
    # over: until the ramp, it is whole.
    left = min(max((hours - ramp) / span, 0.0), 1.0) if span > 0 else 1.0
    return target - reserve * left


def window_length(pool):
    """A pool's window: its window_seconds or its kind's length, or None.

    None where neither says (a monthly pool's month varies) or the length
    is more seconds than a timedelta holds. read_pools has refused a
    length that is not a number of seconds at least 0.
    """
    seconds = pool.get("window_seconds")
    if seconds is None:
        return KIND_WINDOWS.get(pool.get("kind"))
    try:
        return datetime.timedelta(seconds=seconds)
    except OverflowError:
        return None


def new_window_readings(pools, history, now):
    """`history` plus, for each pool whose last reading's window reset less
    than one window ago, a reading of the new window, taken `now`, at zero,
    resetting at the reset plus the window's length (F966, Main 448).

    The reset zeroed the meter, and what was charged since is held in the
    ledger, so the new window's use is known now without a reading: the
    row is as fresh as `now`, however long ago the reset was. A reset a
    whole window ago or more is a stale meter, and a window of unknown
    length is unknown: both are left as they are, no answer. A row that
    cannot be read is left for the readers that refuse it.

    A window of LAZY_WINDOWS begins at its first request, and the dashboard
    records no row of it until then: with no row, or a reset at or before
    `now`, it is at zero until a request begins it, a window from that
    request, so its reading resets a window from `now`. It is known only
    while another pool of its meter was read within a window
    (_meter_read_within); else it is left, no answer (F1242,
    formal/admission_reservation_ledger.tla:UnbegunIsKnown).
    """
    added = []
    for pool in pools:
        length = window_length(pool)
        if not length:
            continue
        try:
            rows = [row for row in pool_readings(history, pool["name"])
                    if parse_time(row["when"]) <= now]
            reset = parse_time(rows[-1]["resets"]) if rows else None
        except (KeyError, TypeError, ValueError, AttributeError):
            continue
        if (pool.get("meter"), pool.get("window")) in LAZY_WINDOWS:
            if ((reset is None or reset <= now)
                    and _meter_read_within(pools, history, pool, now, length)):
                added.append({"pool": pool["name"], "when": now.isoformat(),
                              "used_pct": 0,
                              "resets": (now + length).isoformat(),
                              "source": "window not begun"})
            continue
        if reset is not None and reset <= now < reset + length:
            added.append({"pool": pool["name"], "when": now.isoformat(),
                          "used_pct": 0,
                          "resets": (reset + length).isoformat(),
                          "source": "new window after the reset"})
    return history + added


def _reset_readings(history, name, now):
    """(when, reset) of each reading of pool `name` taken at or before
    `now` (readings_at), oldest first.

    A row whose reset is not after its own `when` is no reading (the
    dashboard once rewrote an ended row as fresh). Raises as readings_at
    does, KeyError on a row with no reset, and ValueError on a null one
    (parse_time).
    """
    rows = [(parse_time(row["when"]), parse_time(row["resets"]))
            for row in readings_at(history, name, now)]
    return [(when, reset) for when, reset in rows if reset > when]


def _meter_read_within(pools, history, pool, now, length):
    """Whether another of `pools` with `pool`'s meter has a reading taken
    at or before `now` and less than `length` ago (_reset_readings).

    The meter is live, so its silence about `pool` is a window not begun.
    A pool that cannot be read has no reading.
    """
    for other in pools:
        if other is pool or other.get("meter") != pool.get("meter"):
            continue
        try:
            readings = _reset_readings(history, other["name"], now)
        except (KeyError, TypeError, ValueError, AttributeError):
            continue
        if any(now < when + length for when, _ in readings):
            return True
    return False


def retired_pools(pools, history, now):
    """The names of the pools whose meter stopped reporting their window
    (F966, Main 449): the window of the pool's last reading ended, and a
    pool of the same meter was read after it ended. Such a window is gone,
    not stale. Its readings are _reset_readings, and a pool that cannot be
    read is left for the readers that refuse it. A meter of
    UNRECORDED_UNSTARTED_METERS retires no pool.
    """
    def readings(name):
        try:
            return _reset_readings(history, name, now)
        except (KeyError, TypeError, ValueError, AttributeError):
            return None
    retired = set()
    for pool in pools:
        meter = pool.get("meter")
        mine = (readings(pool["name"])
                if meter and meter not in UNRECORDED_UNSTARTED_METERS
                else None)
        if not mine or mine[-1][1] > now:
            continue
        ended = mine[-1][1]
        for other in pools:
            if other is pool or other.get("meter") != meter:
                continue
            theirs = readings(other["name"])
            if theirs and any(when > ended for when, _ in theirs):
                retired.add(pool["name"])
                break
    return retired


def judged_windows(pools, history, now):
    """(live, view): the pools whose window is not retired (retired_pools)
    and the history with each new window's reading (new_window_readings),
    the windows check and the pick both judge (F966, Hamming's seat f966j)."""
    retired = retired_pools(pools, history, now)
    live = [pool for pool in pools if pool["name"] not in retired]
    return live, new_window_readings(live, history, now)


def _timed_readings(history, pool):
    """(when, reading) of each reading of `pool`, oldest first.

    Raises ValueError unless each element of `history` is an object and
    each of `pool` has a readable `when`, a `used_pct` that is points
    (admission_reservations.points) and a `resets` that is absent, null or
    a readable time, so no reader of a reading's fields raises anything
    else.
    """
    rows = []
    for row in history:
        if not isinstance(row, dict):
            raise ValueError("a history element that is no reading")
        if row.get("pool") != pool:
            continue
        try:
            when = parse_time(row["when"])
            if row.get("resets") is not None:
                parse_time(row["resets"])
        except (KeyError, ValueError) as error:
            raise ValueError("unreadable reading of " + pool) from error
        if not admission_reservations.points(row.get("used_pct")):
            raise ValueError("unreadable reading of " + pool)
        rows.append((when, row))
    return sorted(rows, key=lambda pair: pair[0])


def pool_readings(history, pool):
    """The readings of `pool`, oldest first (_timed_readings)."""
    return [row for _, row in _timed_readings(history, pool)]


def readings_at(history, pool, now):
    """The readings of `pool` taken at or before `now`, oldest first.

    Under --now a later reading is not yet taken.
    """
    return [row for when, row in _timed_readings(history, pool)
            if when <= now]


def concurrency_is_count(limit):
    """Whether `limit`, a pool's `concurrency`, is a count.

    A count is a whole number of jobs, at least 0, or inf for no limit;
    bool, nan, a fraction and anything not a number are not.
    """
    return (not isinstance(limit, bool) and isinstance(limit, (int, float))
            and limit >= 0 and (limit == float("inf") or limit == int(limit)))


def jobs_on(pool, running):
    """How many of the `running` jobs (each a model or a list of models)
    have a model of one of `pool`'s providers."""
    providers = {name.lower() for name in pool.get("providers", ())}
    return sum(1 for job in running
               if any(provider_of(m) in providers
                      for m in ([job] if isinstance(job, str) else job)))


def concurrency_refusal(pool, running, reserved=0):
    """The reason `pool` is at its concurrency limit, or None."""
    limit = pool.get("concurrency")
    if limit is None:
        return None
    if not concurrency_is_count(limit):
        return ("pool %s has a concurrency limit that is not a count "
                "(%r): refused" % (pool["name"], limit))
    providers = {name.lower() for name in pool.get("providers", ())}
    count = reserved + jobs_on(pool, running)
    if count >= limit:
        return ("pool %s is at its concurrency limit: %d running on %s, "
                "limit %s" % (pool["name"], count,
                              "/".join(sorted(providers)), limit))
    return None


def priority_refusal(pool, job, queued, history, now):
    rows = [row for row in pool_readings(history, pool["name"])
            if parse_time(row["when"]) <= now
            and row.get("resets") is not None]
    if not rows:
        return None
    ceiling = pool_target(pool, rows[-1]["resets"], now)
    return admission_policy.scarcity_refusal(
        pool, history, job, queued, now, ceiling)


def budget_refusal(pool, history, job, now, ceiling=None):
    """Why the job's points do not fit under `pool`'s ceiling, or None.

    The points are the job's reserved and bounded ones; the ceiling is
    pool_target, or `ceiling` when given. Only a pool of a PACED_KINDS
    kind with a window has a ceiling, read from its readings taken by
    `now` (readings_at): a zero-length window has none (Main 485).
    """
    if pool.get("kind") not in PACED_KINDS or pool.get("window_seconds") == 0:
        return None
    name = pool["name"]
    readings = [row for row in readings_at(history, name, now)
                if now - parse_time(row["when"]) <= STALE]
    if not readings:
        return ("no reading of %s in the last day, which is no answer: "
                "refused" % name)
    latest = readings[-1]
    if not latest.get("resets"):
        return ("the last reading of %s names no reset time, which is no "
                "answer: refused" % name)
    if ceiling is None:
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


def period_hours(pool):
    """The length of `pool`'s window in hours: its period_hours, else its
    window_days, else that of its kind (PACED_LINE_KINDS)."""
    if pool.get("period_hours") is not None:
        return pool["period_hours"]
    if pool.get("window_days") is not None:
        return pool["window_days"] * 24.0
    return PACED_LINE_KINDS.get(pool.get("kind"), WEEK_HOURS)


def pace_line(pool, resets, now):
    """The percent `pool` would be at if it drew evenly to its target: the
    target by the share of the period gone (as before F941)."""
    hours = (parse_time(resets) - now).total_seconds() / 3600.0
    gone = 1.0 - min(max(hours / period_hours(pool), 0.0), 1.0)
    return pool.get("target", DEFAULT_TARGET) * gone


def pacing_on():
    """Whether the tracked setting pace_week_pools switches pacing on.
    Settings that cannot be read, or whose pace_week_pools is not a
    boolean, pace: no answer about the switch is no exemption."""
    try:
        with open(SETTINGS, "rb") as stream:
            value = tomllib.load(stream).get("pace_week_pools")
    except (OSError, tomllib.TOMLDecodeError):
        return True
    return value if isinstance(value, bool) else True


def claim_pace_exempt(job):
    """Whether `job`'s claim alone keeps every pace line off it.

    A deciding review of class 1 (or of no class) gates a landing. The
    pool's own exemption is pace_exempt's; the waiting walk asks the claim
    alone (_passes_pace_hold).
    """
    return bool(job.get("deciding") and job.get("class") in (None, 1))


def pace_exempt(pool, job):
    """Whether no pace line holds `job` on `pool`.

    A pool no model_chains entry draws (`chained` False, set by `check`
    from chained_pools) is never paced, nor is a claim claim_pace_exempt
    exempts. credit_pace_refusal asks it; pace_refusal asks
    week_pace_exempt, which widens it.
    """
    return pool.get("chained") is False or claim_pace_exempt(job)


def claim_week_pace_exempt(job):
    """Whether `job`'s claim alone keeps the week pools' pace line off it.

    As claim_pace_exempt, or a deciding review of any class that is not a
    turn, which is on a change's path to landing. A stopgap (Main 877),
    deleted with pacing by F985; until F948's naming of work items lands,
    the deciding flag alone names that path (Main 878). A turn (job_kind
    turn/*) keeps the class gate: its --deciding comes from the
    coordinator's role in the roles table, from wake commands and from
    message text, which grant no exemption (Main 898).
    """
    return claim_pace_exempt(job) or bool(
        job.get("deciding")
        and not job.get("job_kind", DEFAULT_JOB_KIND).startswith(
            TURN_KIND_PREFIX))


def week_pace_exempt(pool, job):
    """Whether the week pools' pace line (pace_refusal) leaves `job` alone.

    As pace_exempt, or a claim claim_week_pace_exempt exempts, or a
    coordinator's turn with a worker pool to dispatch to
    (job["dispatch_pools"], idle_worker_pools; F1263). Outage work never
    reaches a pace line: admit returns before it (F998). The API credit
    keeps pace_exempt.
    """
    return (pace_exempt(pool, job) or claim_week_pace_exempt(job)
            or bool(job.get("dispatch_pools")))


def paced_reading(rows, now):
    """The last of `rows` (a pool's readings with a reset, oldest first),
    or None when there is none or it is older than STALE: budget_refusal
    has refused such a job already, so there is nothing to pace."""
    if not rows or now - parse_time(rows[-1]["when"]) > STALE:
        return None
    return rows[-1]


def job_draw(pool, job):
    """The points held for other jobs on `pool` and the job's own bound
    (None when it has none), as the ceiling counts them."""
    name = pool["name"]
    return (job.get("reserved_points", {}).get(name, 0.0),
            job.get("cost_bounds", {}).get(name,
                                           job.get("cost_bound_points")))


def pace_refusal(pool, history, job, now, pacing=None):
    """Why the job's draw would put `pool` ahead of its pace line, or None.

    The pace line is F976's. pacing_on switches it; its rule file
    (docs/rules/process/pace-week-pools-until-planning.md) says what F985
    does on its date.

    Only a perishable pool with a window of a week or more is paced
    (PACED_LINE_KINDS), and not the API credit, a grant that
    credit_pace_refusal paces from its last reading (F1152). The draw is the
    points held for other jobs and the job's bound (job_draw). A deciding
    review of any class that is not a turn is not paced, a stopgap until
    F985 (week_pace_exempt). The last ramp_hours before the reset are not
    paced: the ceiling is the ramp's (russ, 2026-10-18: "ramp up spend on
    Thursday"). A pool no model_chains entry draws is not paced until one
    does (pace_exempt; russ, 2026-11-15, Main 463). The draw is compared
    with the larger of that line and the job's own bound, so at the start of
    a window, where the line and the reading are 0, one job fits and a
    second waits for the line (F1082). With no fresh reading taken by `now`
    (readings_at, paced_reading), or on a zero-length window, there is
    nothing to pace.
    """
    if (pool.get("kind") not in PACED_LINE_KINDS or funds_api(pool)
            or pool.get("window_seconds") == 0):
        return None
    if pacing is None:
        pacing = pacing_on()
    if week_pace_exempt(pool, job) or not pacing:
        return None
    name = pool["name"]
    latest = paced_reading(
        [row for row in readings_at(history, name, now)
         if row.get("resets") is not None],
        now)
    if latest is None:
        return None
    hours = (parse_time(latest["resets"]) - now).total_seconds() / 3600.0
    if pool.get("ramp_hours") and hours <= pool["ramp_hours"]:
        return None
    reserved, bound = job_draw(pool, job)
    line = max(pace_line(pool, latest["resets"], now), bound or 0.0)
    if latest["used_pct"] + reserved + (bound or 0.0) > line:
        return ("%s at %.1f%% plus %.2f reserved and %.2f job points would "
                "be ahead of its pace line of %.1f%% (the target by the "
                "share of its period gone, at least the job's points; "
                "pace_week_pools is on): refused"
                % (name, latest["used_pct"], reserved, bound or 0.0, line))
    return None


def funds_api(pool):
    """Whether `pool` funds an `api/MODEL` job (pools_of, by `providers` or
    by `routes`): the promotional Anthropic API credit. It reads only the
    pool's `providers` and `routes` keys."""
    return bool(pools_of(API_PROVIDER + "/", [pool]))


def credit_anchor(rows):
    """The first of `rows` (a pool's readings, oldest first) in the run at
    the latest one's level and reset: where its meter last moved. The
    history's horizon bounds it, so an older one is taken as later, which
    earns less."""
    latest = rows[-1]
    anchor = latest
    for row in reversed(rows):
        if (row["used_pct"] != latest["used_pct"]
                or row.get("resets") != latest["resets"]):
            break
        anchor = row
    return anchor


def credit_line(pool, anchor, resets, now):
    """The percent the credit may stand at now: from the `anchor` reading
    to the pool's target at its expiry `resets`, by the share of that time
    gone (formal/admission_grant_pace.tla, RebasedLine). The anchor is
    never after `now`: credit_pace_refusal, its one caller, takes it from
    the readings at or before `now`."""
    target = pool.get("target", DEFAULT_TARGET)
    start = parse_time(anchor["when"])
    span = (parse_time(resets) - start).total_seconds()
    if span <= 0:
        return target
    gone = min((now - start).total_seconds() / span, 1.0)
    return anchor["used_pct"] + (target - anchor["used_pct"]) * gone


def credit_pace_refusal(pool, history, job, now):
    """Why the job's draw would put the API credit over its pace, or None.

    The pace line is credit_line (F1152; russ, 2026-11-20: "Spend
    promotional deliberately"). The credit is a grant that expires, so its
    remainder is paced from the reading at which its meter last moved
    (credit_anchor) to its target by the expiry, not from the window's
    start: a pool above that line is not held off until it catches up, and a
    job far above the share the time since that reading has earned is
    refused. It is not pace_week_pools' to switch off. The jobs pace_exempt
    names are not paced (not week_pace_exempt's wider set, which
    pace_refusal uses), nor is a job with no fresh reading (paced_reading)
    or on a zero-length window.
    """
    if (not funds_api(pool) or pool.get("window_seconds") == 0
            or pace_exempt(pool, job)):
        return None
    name = pool["name"]
    rows = [row for row in pool_readings(history, name)
            if parse_time(row["when"]) <= now
            and row.get("resets") is not None]
    latest = paced_reading(rows, now)
    if latest is None:
        return None
    anchor = credit_anchor(rows)
    reserved, bound = job_draw(pool, job)
    line = credit_line(pool, anchor, latest["resets"], now)
    if latest["used_pct"] + reserved + (bound or 0.0) > line:
        return ("%s at %.1f%% plus %.2f reserved and %.2f job points would "
                "be ahead of its pace line of %.1f%% (from its reading of "
                "%.1f%% at %s to its target of %g%% by its expiry %s): "
                "refused"
                % (name, latest["used_pct"], reserved, bound or 0.0, line,
                   anchor["used_pct"], anchor["when"],
                   pool.get("target", DEFAULT_TARGET), latest["resets"]))
    return None


def chained_pools(chains, pools):
    """The names of the pools some entry of `chains` (a model_chain.Chains)
    draws, deciding or not: the pools pace_refusal paces and screen_refusal
    leaves alone (F976)."""
    return set(chain_models(chains, pools))


def chain_models(chains, pools):
    """{pool name: the entries of `chains` that draw it, sorted}, for the
    pools some entry draws."""
    entries = {model for role in chains.roles.values()
               for model in role.models + role.non_deciding}
    drawn = {}
    for model in sorted(entries):
        for pool in pools_of(model, pools):
            drawn.setdefault(pool["name"], []).append(model)
    return drawn


def mark_chained(pools, chains_path, stderr):
    """Set each pool's `chained` from the chain file at `chains_path`, and
    `chain_models`, the entries that draw it (chain_models).

    A file that cannot be read sets none, so neither exemption applies:
    every pool is paced and held to one screen at a time, since no answer
    about the chains is no exemption, and no pool is a worker pool a turn
    may be exempt for (idle_worker_pools).
    """
    try:
        drawn = chain_models(model_chain.load_chains(chains_path), pools)
    except model_chain.ChainError as error:
        print("admission: cannot read the chain file (%s); every pool is "
              "paced and held to one screen at a time" % error, file=stderr)
        return
    for pool in pools:
        pool["chained"] = pool["name"] in drawn
        pool["chain_models"] = drawn.get(pool["name"], [])


def screen_refusal(pool, job):
    """The reason a screen already runs on `pool`, a pool no chain draws
    or one whose chains are unknown, or None (F976; russ, 2026-11-15, Main
    466: one screen at a time per pool). `job["running_screens"]` are the
    screens' foremen now that an open reservation started (set_slots,
    F1260): one not yet admitted, or deferring, holds no place. Admission is
    not told whether the job it judges is a screen; on a pool no chain
    draws, the jobs are the screens, so any job there waits for the
    screen that runs. Only a pool a chain is known to draw is exempt."""
    if pool.get("chained") is True:
        return None
    why = ("which no chain draws" if pool.get("chained") is False
           else "whose chains are unknown")
    if job.get("screen_slots", {}).get(pool["name"], 0):
        return ("a screen is reserved on %s, %s: one screen at a time "
                "per pool: refused" % (pool["name"], why))
    for entries in job.get("running_screens", ()):
        if any(pool in pools_of(entry, [pool]) for entry in entries):
            return ("a screen already runs on %s, %s: one screen at a time "
                    "per pool (russ, 2026-11-15): refused"
                    % (pool["name"], why))
    return None


# The variables that select a repository, its objects or its refs: a
# snapshot of the list `git rev-parse --local-env-vars` prints in git
# 2.43, plus GIT_NAMESPACE.
REPOSITORY_GIT_VARIABLES = frozenset((
    "GIT_ALTERNATE_OBJECT_DIRECTORIES", "GIT_CONFIG",
    "GIT_CONFIG_PARAMETERS", "GIT_CONFIG_COUNT", "GIT_OBJECT_DIRECTORY",
    "GIT_DIR", "GIT_WORK_TREE", "GIT_IMPLICIT_WORK_TREE", "GIT_GRAFT_FILE",
    "GIT_INDEX_FILE", "GIT_NO_REPLACE_OBJECTS", "GIT_REPLACE_REF_BASE",
    "GIT_PREFIX", "GIT_SHALLOW_FILE", "GIT_COMMON_DIR", "GIT_NAMESPACE"))


def main_checkout_env(tools):
    """(main, env) for a git command that reads the tip of main: main is the
    checkout above lanes/ for the tools of a lane (<main>/lanes/lane-N/tools/
    agents), else the checkout that holds `tools` (main's own:
    <main>/tools/agents, which the drainer runs): not the lane's own files, so
    a job launched with a lane's older tools still sees an outage opened on
    main since. env is the caller's with the variables that select a
    repository, its objects or its refs (REPOSITORY_GIT_VARIABLES) stripped,
    and GIT_CEILING_DIRECTORIES set so git finds main's own repository,
    nowhere else: not above main (a plain directory below a home directory of
    dotfiles), not the one the caller's environment names."""
    checkout = os.path.dirname(os.path.dirname(tools))
    main = os.path.realpath(
        admission_policy.main_checkout_of(checkout) or checkout)
    env = {name: value for name, value in os.environ.items()
           if name not in REPOSITORY_GIT_VARIABLES}
    env["GIT_CEILING_DIRECTORIES"] = os.path.dirname(main)
    return main, env


def row_line(row, tools=TOOLS):
    """The first line of follow-up row `row`'s file at the tip of main, or
    None when it cannot be read (no repository, no such row, git's failure).
    Main and the environment are main_checkout_env's. OSError when git cannot
    run."""
    main, env = main_checkout_env(tools)
    shown = subprocess.run(
        ["git", "-C", main, "show",
         "refs/heads/main:" + followups.row_file(row)],
        capture_output=True, text=True, check=False, env=env)
    if shown.returncode != 0:
        return None
    return shown.stdout.split("\n")[0]


def _row_line_parsed(line):
    """The row line as followups.COLUMNS, or None if absent or not six."""
    if line is None:
        return None
    fields = line.split("\t")
    if len(fields) != len(followups.COLUMNS):
        return None
    return dict(zip(followups.COLUMNS, fields))


def _open_outage(parsed):
    """The parsed row while it is an open OUTAGE, else None."""
    if parsed is None:
        return None
    if not (parsed["trigger"].strip().startswith("OUTAGE")
            and followups.is_open(parsed)):
        return None
    return parsed


def row_is_open_outage(row, tools=TOOLS):
    """Whether the first line of follow-up row `row` is an open outage.

    A row that cannot be read is not one: no answer is no exemption.
    """
    try:
        return _open_outage(
            _row_line_parsed(row_line(row, tools))) is not None
    except (OSError, ValueError):
        # OSError: git cannot run; ValueError: its output is not UTF-8
        # (UnicodeDecodeError, text=True).
        return False


def _outage_record(record, prefix):
    """The (id, parsed row) of a line-1 git grep record, else None. The
    grep reads refs/heads/main over the followups directory alone, so each
    record's path carries `prefix`. The record is the path, the line number
    and the line, split on the first two NULs only (-n -z): -I skips files
    git judges binary, but git looks only at the start of a file, so a
    later NUL stays in the line, where the six-column check rejects it."""
    raw_path, number, raw_line = record.split(b"\0", 2)
    if number != b"1":
        return None
    try:
        path = raw_path.decode("utf-8")
        line = raw_line.decode("utf-8")
    except UnicodeDecodeError:
        return None
    row = followups.id_of(path[len(prefix):])
    if row is None:
        return None
    parsed = _open_outage(_row_line_parsed(line))
    if parsed is None or parsed["id"] != row:
        return None
    return row, parsed


def outage_rows(tools=TOOLS):
    """The open OUTAGE rows at the tip of main, as (id, parsed row) pairs in
    followups.number_order, from one git grep that matches every line that
    contains OUTAGE, of which only each file's first line is kept. A
    malformed or non-UTF-8 row is skipped. None means the rows cannot be read
    (no repository or git failure); no matches is []. OSError when git cannot
    run."""
    main, env = main_checkout_env(tools)
    # git grep's usage (read 2026-11-25): -n shows line numbers, -I skips
    # binary files and -z prints NUL after filenames. The -n -z record is
    # path, line number and contents, NUL-separated. Bytes keep one row's
    # encoding from hiding the rest; _outage_record takes only line 1.
    # --no-color: main's .git/config may set color.grep (or color.ui) to
    # always, which wraps each match in ANSI escapes even into a pipe and
    # would hide the OUTAGE text and the line number from the checks.
    found = subprocess.run(
        ["git", "-C", main, "grep", "--no-color", "-n", "-z", "-I",
         "-e", "OUTAGE", "refs/heads/main", "--",
         followups.FOLLOWUPS_DIR_PATH + "/"],
        capture_output=True, check=False, env=env)
    if found.returncode == 1:
        return []
    if found.returncode != 0:
        return None
    prefix = "refs/heads/main:" + followups.FOLLOWUPS_DIR_PATH + "/"
    rows = []
    for record in found.stdout.split(b"\n"):
        if not record:
            continue
        row = _outage_record(record, prefix)
        if row is not None:
            rows.append(row)
    rows.sort(key=lambda item: followups.number_order(item[0]))
    return rows


def outage_row(job, now, tools=TOOLS):
    """The open follow-up row of an outage that `job`'s live work claims
    name (F998), else None. An expired claim, or one naming a closed,
    unreadable or non-outage row, exempts nothing."""
    for claim in admission_policy.claims(job.get("work_claims", [])):
        row = claim.get("outage")
        if row is None:
            continue
        if ("expires_at" in claim and admission_reservations.instant(
                claim["expires_at"]) <= now):
            continue
        if row_is_open_outage(row, tools):
            return row
    return None


# The one quota rule (russ, 2026-11-29).
#
#
# russ, 2026-11-29: "I want you to redesign our quota spend regime. Look to
# achieve the goals with the simplest approach possible."; of the design
# below: "For the quota redesign details and the visibility change, I approve
# it."
#
# A pool whose window is a week or longer has a line: LINE_END percent by the
# share of the window gone. A job is admitted while the pool's latest reading
# is at or under the line plus the job's allowance: none for a worker,
# COORDINATOR_ALLOWANCE points for a coordinator's turn, so that coordinators
# can still dispatch to other pools when their own pool is a little over (or
# russ's own use has pushed it over). A shorter window (five-hour, daily) is
# not paced: it admits until its reading says it is used up.
#
# The rule reads the meter and nothing else. It estimates no job's cost,
# reserves nothing and knows no exemption (an outage, a deciding review and
# a dispatching turn are judged like any job). What runs when the line is
# crossed finishes; the line is cumulative, so spending over it now is a
# longer wait later. Each pool is judged alone: a pool that cannot answer
# refuses its own jobs and no other pool's.

# The percent a paced pool's line reaches at its reset: as close to all of
# it as fits without reaching the provider's hard limit (russ, 2026-10-18:
# "as close to 100% spent as possible without going over").
LINE_END = 99.0

# The points over its line a coordinator's turn is admitted at.
COORDINATOR_ALLOWANCE = 10.0

# russ, 2026-11-29, of that allowance: "We can raise it for just this
# week". The Claude week stood 25 points over its line when the rule
# landed, which 10 points would have held every coordinator out of for a
# day. (points, from, until): until is that week's reset, after which the
# allowance is COORDINATOR_ALLOWANCE again and this constant can go.
RAISED_ALLOWANCE = (30.0, "2026-11-29T00:00:00Z", "2026-12-04T08:00:00Z")


def coordinator_allowance(now):
    """The points over its line a coordinator's turn is admitted at
    `now`."""
    points, start, end = RAISED_ALLOWANCE
    if parse_time(start) <= now < parse_time(end):
        return points
    return COORDINATOR_ALLOWANCE

# The percent at which any pool is used up.
USED_UP = 100.0

# The hours of a paced pool's window, by kind; a pool's period_hours or
# window_days overrides it.
LINE_HOURS = {"weekly": 168.0, "monthly": 30 * 24.0}

# A paced pool's reading older than this is no reading: the dashboard
# reads each meter every few minutes, so a day without one is a broken
# meter, and a paced pool with a broken meter refuses its own jobs.
LINE_STALE = datetime.timedelta(days=1)


def line_hours(pool):
    """The hours of `pool`'s window, or None when it is not paced."""
    if pool.get("window_seconds") == 0:
        return None
    if pool.get("kind") not in LINE_HOURS:
        return None
    if pool.get("period_hours") is not None:
        return float(pool["period_hours"])
    if pool.get("window_days") is not None:
        return pool["window_days"] * 24.0
    return LINE_HOURS[pool["kind"]]


def line_reading(rows, now):
    """The last of `rows` (one pool's readings) taken at or before `now`
    whose window has not ended, or None: an ended window's reading says
    nothing of the window that follows it, which begins at zero."""
    best = None
    for row in rows:
        when = parse_time(row["when"])
        if when > now:
            continue
        if best is None or when >= parse_time(best["when"]):
            best = row
    if best is None:
        return None
    if best.get("resets") is not None and parse_time(best["resets"]) <= now:
        return None
    return best


def line_at(pool, resets, now):
    """The percent `pool`'s line stands at `now`, its window ending at
    `resets`."""
    hours = line_hours(pool)
    left = (parse_time(resets) - now).total_seconds() / 3600.0
    gone = 1.0 - min(max(left / hours, 0.0), 1.0)
    return LINE_END * gone


def line_opens_at(pool, resets, used, allowance):
    """When `pool`'s line plus `allowance` reaches `used`, or None when it
    does not before the reset."""
    need = (used - allowance) / LINE_END
    if need > 1.0:
        return None
    hours = line_hours(pool)
    return parse_time(resets) - datetime.timedelta(
        hours=hours * (1.0 - max(need, 0.0)))


def quota_refusal(pool, rows, coordinator, now):
    """Why `pool` does not admit a job now, or None.

    `rows` are the pool's readings (each with `when`, `used_pct` and
    `resets`); `coordinator` says the job has the allowance, and may name
    what it is (waited_on) for the refusal's text. A pool with no reading
    of its current window has used none of it.
    """
    name = pool["name"]
    reading = line_reading(rows, now)
    if reading is None:
        return None
    used = float(reading["used_pct"])
    if used >= USED_UP:
        return "%s is used up (%.1f%%) until its reset%s: refused" % (
            name, used, _line_at_text(reading.get("resets")))
    if line_hours(pool) is None or reading.get("resets") is None:
        return None
    if now - parse_time(reading["when"]) > LINE_STALE:
        return ("%s has no reading in the last day, so its line cannot be "
                "judged: refused (this pool only)" % name)
    allowance = coordinator_allowance(now) if coordinator else 0.0
    at = line_at(pool, reading["resets"], now)
    limit = min(at + allowance, LINE_END)
    if used <= limit:
        return None
    opens = line_opens_at(pool, reading["resets"], used, allowance)
    return ("%s is at %.1f%%, over its line of %.1f%%%s: refused; it "
            "opens %s" % (
                name, used, at,
                " plus %g for %s" % (
                    allowance, coordinator if isinstance(coordinator, str)
                    else "a coordinator's turn") if coordinator else "",
                "about " + _line_stamp(opens) if opens is not None
                else "at its reset" + _line_at_text(reading["resets"])))


def _line_stamp(when):
    return when.astimezone(datetime.timezone.utc).strftime(
        "%Y-%m-%dT%H:%MZ")


def _line_at_text(resets):
    return "" if resets is None else " at " + _line_stamp(parse_time(resets))


def decision_row(now, admitted, reason, job, owner, pools, history):
    """One decision, as the decisions log keeps it: when, whether the job
    was admitted, the refusal's reason, whether it is a job or a
    coordinator's turn, its owner, and each pool judged with the reading,
    line and limit it was judged by (None where the pool has no line)."""
    judged = []
    for pool in pools:
        row = {"name": pool["name"], "used_pct": None, "line": None,
               "limit": None}
        try:
            reading = line_reading(pool_readings(history, pool["name"]), now)
        except ValueError:
            reading = None
        if reading is not None:
            row["used_pct"] = reading["used_pct"]
            if line_hours(pool) is not None and reading.get("resets"):
                at = line_at(pool, reading["resets"], now)
                allowance = (coordinator_allowance(now)
                             if waited_on(job) else 0.0)
                row["line"] = at
                row["limit"] = min(at + allowance, LINE_END)
        judged.append(row)
    return {"at": now.isoformat(), "admitted": admitted,
            "kind": ("turn" if is_turn(job) else
                     "review" if job.get("deciding") else "job"),
            "owner": owner,
            "pools": judged, "reason": reason}


def record_decision(row):
    """Append `row` to the decisions log (DEFAULT_DECISIONS) as one line,
    in one write, so that concurrent checks do not interleave. The log is
    a record, not an input: a log that cannot be written changes no
    decision."""
    try:
        path = expand(DEFAULT_DECISIONS)
        if path is None:
            return
        line = (json.dumps(row, sort_keys=True) + "\n").encode()
        fd = os.open(path, os.O_WRONLY | os.O_APPEND | os.O_CREAT, 0o600)
        try:
            os.write(fd, line)
        finally:
            os.close(fd)
    except (OSError, TypeError, ValueError):
        return


def admit(pool, history, job, running, queued, now, pacing=None):
    """Whether `job` may start in `pool` now: a Decision.

    The physical checks (the pool's concurrency, one screen at a time on a
    pool no chain draws) and then the one quota rule, quota_refusal:
    the pool's reading against its line, plus the allowance of a
    coordinator's turn. Nothing else withholds a job, and no job is
    exempt. `queued` and `pacing` are no longer read.
    """
    reason = (concurrency_refusal(
        pool, running, job.get("reserved_slots", {}).get(pool["name"], 0))
              or screen_refusal(pool, job)
              or line_refusal(pool, history, job, now))
    return Decision(reason is None, reason or "admitted")


def is_turn(job):
    """Whether `job` is a coordinator's turn."""
    return job.get("job_kind", DEFAULT_JOB_KIND).startswith(TURN_KIND_PREFIX)


def waited_on(job):
    """What `job` is when other work waits on it, else None: a
    coordinator's turn, which sends work to the other pools, or a deciding
    review, which a change in flight lands on (russ, 2026-11-29, asked
    whether review seats have the allowance: "It's your design. Should we
    allow it?"). Such a job has the allowance over its pool's line; the
    allowance is bounded, so it is no exemption."""
    if is_turn(job):
        return "a coordinator's turn"
    if job.get("deciding"):
        return "a deciding review"
    return None


def line_refusal(pool, history, job, now):
    """quota_refusal of `job` on `pool`, from the readings in
    `history`. A pool whose readings cannot be read refuses its own jobs."""
    try:
        rows = pool_readings(history, pool["name"])
    except ValueError as error:
        return "%s: %s, which is no answer: refused (this pool only)" % (
            pool["name"], error)
    return quota_refusal(pool, rows, waited_on(job), now)


def open_pools(pools, history, now):
    """The names of the pools a worker's job would pass the quota rule on now,
    for a refusal to name."""
    return [pool["name"] for pool in pools
            if line_refusal(pool, history, {}, now) is None]


def pick_view(model, pools, history, ledger_body, measurements, running, now,
              job_kind=DEFAULT_JOB_KIND):
    """What the model chain's pick weighs of admission for `model` now,
    changing nothing: {"refused", "window_end", "service"}.

    `refused` is why admit would refuse a job of `job_kind` on one of the
    model's pools (pools_of) now: its concurrency, or its ceiling against
    the points the ledger `ledger_body` holds there and the job's bound,
    the pool's job_cost_bound_points or the measured maximum. The scarcity
    witness, which needs the queue, is not asked. `window_end` is the
    earliest reset of those pools' latest readings and `service` the
    longest measured service of such a job there; each is None when
    nothing says.

    A zero window's end is pick_cost.ENDS_NOW.

    The pools and readings are those check judges (judged_windows): a
    retired window is not weighed, and a window reset less than a window
    ago is the new window. A malformed ledger raises ValueError.
    """
    ledger = admission_reservations.Ledger(copy.deepcopy(ledger_body))
    ledger.reconcile(now, measurements)
    live, history = judged_windows(pools, history, now)
    refused, ends, services, zero = None, [], [], False
    for pool in pools_of(model, live):
        name = pool["name"]
        sample = admission_reservations.measured_maximum(
            measurements, name, job_kind, now)
        bound = pool.get("job_cost_bound_points")
        if bound is None and sample is not None:
            bound = sample["points"]
        if sample is not None and "service_seconds" in sample:
            services.append(sample["service_seconds"])
        job = {"reserved_points": {name: ledger.reserved(name)},
               "cost_bounds": {name: bound}}
        refused = (refused or concurrency_refusal(pool, running)
                   or line_refusal(pool, history, {"job_kind": job_kind},
                                   now))
        if pool.get("window_seconds") == 0:
            zero = True
            continue
        rows = [row for row in pool_readings(history, name)
                if parse_time(row["when"]) <= now
                and row.get("resets") is not None]
        if rows:
            ends.append(rows[-1]["resets"])
    end = None
    if zero:
        end = pick_cost.ENDS_NOW
    elif ends:
        # One form, so that the pick may order the ends as text.
        end = min(map(parse_time, ends)).strftime("%Y-%m-%dT%H:%M:%SZ")
    return {"refused": refused, "window_end": end,
            "service": max(services) if services else None}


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
    """The [[pool]] tables of the pools file, over the seed's.

    A named file that does not exist or cannot be read is an InputError,
    which main answers with a refusal: a wrong DCFS_POOLS would otherwise
    turn off every limit. Only the default file may be missing (the seed
    then stands). Tables its readers cannot index are an InputError too
    (pool_table), and so is a window_seconds that is not a number of seconds
    at least 0 (admission_reservations.points: no bool, since False == 0),
    so no reader downstream sees one.
    """
    real = expand(path)
    try:
        if real is None:
            raise FileNotFoundError(path)
        seed = model_chain.config_seed("pools.toml")
        pools = model_chain.load_config(
            seed, real, expand(DEFAULT_POOLS)).get("pool", [])
        with open(seed, "rb") as f:
            seeded = tomllib.load(f).get("pool", [])
        if not isinstance(pools, list) or not all(
                pool_table(pool) for pool in pools):
            raise ValueError("[[pool]] is not a list of tables, each with a "
                             "string name and lists of strings for routes "
                             "and providers")
        bad = [pool["name"] for pool in pools if "window_seconds" in pool
               and not admission_reservations.points(pool["window_seconds"])]
        if bad:
            raise ValueError("the window_seconds of %s is not a number of "
                             "seconds at least 0" % ", ".join(bad))
    except (OSError, ValueError) as error:
        raise InputError("pools file", error) from error
    return zero_windows(seed_ramps(pools, seeded))


def zero_windows(pools):
    """`pools` with `window_seconds = 0` on each pool metered only by
    availability marks that sets no window length. Such a pool is a free
    or local one, which russ's one-perishable-pool model gives a
    zero-length window: no ramp and no reserve, only the physical checks
    (Main 485, F979)."""
    return [dict(pool, window_seconds=0)
            if (pool.get("meter") == "availability_mark"
                and "window_seconds" not in pool) else pool
            for pool in pools]


def pool_table(pool):
    """Whether `pool` is a [[pool]] table the readers can index: a table
    with a string name, whose routes and providers, where given, are lists
    of strings (pools_of, deferred_launch.buckets_of)."""
    return (isinstance(pool, dict) and isinstance(pool.get("name"), str)
            and all(isinstance(pool.get(key, []), list)
                    and all(isinstance(item, str) for item in pool.get(key, []))
                    for key in ("routes", "providers")))


RAMP_KEYS = ("ramp_hours", "ramp_target")


def seed_ramps(pools, seeded):
    """`pools` with the ramp of the seed's pool of the same name where a
    pool sets no ramp key. A local pools file replaces the seed's pool list
    whole (model_chain.merge_config), and Main 411 rules the ramp for the
    Claude week, so a local file that does not mention it keeps it; a local
    ramp key overrides the seed's, and ramp_hours = 0 turns it off."""
    ramps = {pool.get("name"): {key: pool[key] for key in RAMP_KEYS
                                if key in pool} for pool in seeded}
    return [pool if any(key in pool for key in RAMP_KEYS)
            else dict(ramps.get(pool.get("name"), {}), **pool)
            for pool in pools]


def turn_logs(sessions, pools, now, cache_dir=None):
    """The logged reads of coordinator sessions in the
    directory `sessions` over the last MEASURE_SPAN, by pool of each
    session's model: {pool: {session: [(seconds, "start"|"finish", cached
    reads)]}}, admission_reservations.measure's input. Claude result usage
    has no timestamp: only a complete pair of dcfs_turn stamps can place it
    in a meter interval (Main 381). Unstamped Claude logs remain unpriced.
    Each log is read through funding.read_turn_log, from `cache_dir` if
    given (F1000)."""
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
        try:
            logged = funding.read_turn_log(state + ".turns.jsonl",
                                           cache_dir)["events"]
        except OSError:
            continue
        if session["backend"] == "claude":
            events = claude_turn_events(logged, since)
        else:
            events = []
            for item in logged:
                event = step_event(item, since)
                if event is not None:
                    events.append(event)
        label = name[:-len(admission_policy.SESSION_SUFFIX)]
        for pool in pools_of(session["model"], pools):
            logs.setdefault(pool["name"], {})[label] = events
    return logs


def turn_log_cache(out):
    """The directory of the turn-log offsets kept beside the measurements
    `out`, an expanded path (read_turn_log's cache_dir)."""
    return os.path.join(os.path.dirname(os.path.abspath(out)),
                        TURN_LOG_OFFSETS)


def read_ahead(sessions, main_transcripts, out, now):
    """Read what grew in the turn logs and transcripts, measuring nothing.

    The logs are the coordinator turn logs of `sessions` and Main's
    transcripts, read into the offsets kept beside the measurements `out`,
    as measure does (F1000): the dashboard refresh calls it before it
    takes the dashboard lock, so the measure it runs under the lock reads
    only what grew since. Each cache file is replaced whole, so a reader
    beside it sees an old or a new one. What cannot be read is left to
    measure, which says so.
    """
    directory = os.path.dirname(os.path.abspath(out))
    try:
        names = sorted(os.listdir(sessions))
    except OSError:
        names = []
    for name in names:
        if name.endswith(admission_policy.SESSION_SUFFIX):
            try:
                funding.read_turn_log(
                    os.path.join(sessions, name + ".turns.jsonl"),
                    turn_log_cache(out))
            except OSError:
                # The measure under the lock reads the log and reports it.
                pass
    try:
        funding.read_main(main_transcripts, now - MEASURE_SPAN, now,
                          state=os.path.join(directory, MAIN_OFFSETS))
    except OSError:
        # The measure under the lock reads the transcripts and reports it.
        pass


def claude_turn_events(logged, since):
    """Place result cache reads at completed turns' end, never at file mtime.

    `logged` is the turn log's events (funding.read_turn_log). The result's
    usage totals the request usage; assistant message usage is
    deliberately not added again. Missing end stamps cannot prove completion
    or a service envelope, so they yield no measurement.
    """
    events = []
    started = None
    reads = 0
    for event in logged:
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


def step_event(event, since):
    """(seconds, kind, cached reads) of an opencode step_start or
    step_finish event of a turn log (funding.read_turn_log), or of
    foreman_session's stamp of a turn's start ("turn"), at or after
    `since`; else None."""
    if event.get("type") not in (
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
    """The readings of pools_history.json.

    An empty list when the file does not exist yet, so a pool with a
    ceiling has no reading and refuses. A history that is not a list of
    objects is an InputError.
    """
    try:
        history = read_json(path, "history")
    except InputError as error:
        if isinstance(error.__cause__, FileNotFoundError):
            return []
        raise
    if not (isinstance(history, list)
            and all(isinstance(row, dict) for row in history)):
        raise InputError("history", ValueError("not a list of readings"))
    return history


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


def chain_funding(ledger, pools, history, measurements, inputs, now):
    """The reservations and stranded-supply breaches of every coordinator
    chain with queued dependent jobs (Main 392-393, 400;
    formal/admission_chain_reference.tla), read now: each level's seat from
    its live session state (Main's is the claude provider), its tokens per
    job from the measure producer (`funding.chain`), priced at its seat
    pools' fitted rates; the demand from the deferred worker launches of
    each chain's leaf coordinator; the workers' supply in jobs from their
    joint pools before the earliest reset of a paying seat. Chains are
    funded one after another against the quota the earlier ones left, in
    the order the deferred sweep starts their first launches (launcher
    class, then oldest). Unknown inputs reserve nothing
    (admission_chain.fund); the reason says which input."""
    try:
        with open(inputs["efforts"], encoding="utf-8") as stream:
            roster = stream.read()
    except OSError:
        return []
    measurements = measurements if isinstance(measurements, dict) else {}
    funding_body = measurements.get("funding")
    funding_body = funding_body if isinstance(funding_body, dict) else {}
    context = {
        "tree": admission_chain.dispatch_tree(roster),
        "numbers": tell.foremen(roster), "funding": funding_body,
        "rates": _seat_rates(measurements, pools),
        "latest": _fresh_readings(pools, history, now),
        "ledger": ledger, "pools": pools, "history": history,
        "inputs": inputs, "now": now}
    latest = context["latest"]
    context["remaining"] = {
        pool["name"]: max(0.0, pool_target(
            pool, latest[pool["name"]]["resets"], now)
            - latest[pool["name"]]["used_pct"]
            - ledger.reserved(pool["name"]))
        for pool in pools if pool["name"] in latest}
    demand, order = _chain_demand(inputs)
    return [_fund_chain(leaf, model, count, context)
            for (leaf, model), count in sorted(
                demand.items(), key=lambda item: (order[item[0]], item[0]))]


def _seat_rates(measurements, pools):
    """Points per cache read of each pool, as measured; a zero-window seat
    (a local slot pool) holds no points."""
    rates = {name: row.get("points_per_read") for name, row in
             (measurements.get("rates") or {}).items()
             if isinstance(row, dict)}
    for pool in pools:
        if pool.get("window_seconds") == 0:
            rates[pool["name"]] = 0
    return rates


def _fresh_readings(pools, history, now):
    """Each pool's latest reading by `now`, if it is fresh and its window
    has not reset."""
    latest = {}
    for pool in pools:
        rows = [row for row in pool_readings(history, pool["name"])
                if parse_time(row["when"]) <= now]
        if (rows and rows[-1].get("resets")
                and now - parse_time(rows[-1]["when"]) <= STALE
                and parse_time(rows[-1]["resets"]) > now):
            latest[pool["name"]] = rows[-1]
    return latest


def _chain_demand(inputs):
    """The deferred worker launches per (leaf coordinator, model), and each
    key's funding order: the earliest (launcher class, since) of its
    launches."""
    demand = {}
    order = {}
    for record in deferred_launch.load(inputs["deferred"]):
        state = (record.get("env") or {}).get("DCFS_DISPATCHER_STATE")
        raw = (model_chain.flag_values(record["argv"], ("--model",))
               or [None])[-1]
        model = raw
        if raw is None:
            # A model-less --role re-picks when retried, but its current
            # resolved entry still needs coordinator funding (F941).
            model = next(iter(record.get("entries", [])), None)
        model = model.strip() if isinstance(model, str) else None
        leaf = (tell.coordinator_name(state, inputs["efforts"])
                if isinstance(state, str) else None)
        if leaf and model:
            key = (leaf, model)
            demand[key] = demand.get(key, 0) + 1
            first = (deferred_launch.launcher_class(record), record["since"])
            order[key] = min(order.get(key, first), first)
    return demand, order


def _fund_chain(leaf, model, count, context):
    """The funding body of the chain above `leaf` for `count` jobs on
    `model`; takes its reservations out of `context["remaining"]`."""
    try:
        owners = admission_chain.chain(leaf, context["tree"])
    except ValueError as error:
        return {"leaf": leaf, "model": model, "reservations": [],
                "breaches": [], "uncertain": [
                    {"owner": leaf, "reason": str(error), "chain": [leaf]}]}
    levels, resets = _chain_levels(owners, context)
    costs, leaf_jobs, why = _leaf_supply(model, resets, context)
    remaining = context["remaining"]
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
        breach["window_end"] = context["latest"][breach["pool"]]["resets"]
    return body


def _chain_levels(owners, context):
    """Each owner's seat and price per job, and the resets of the fresh
    seat pools that pay."""
    pools, inputs = context["pools"], context["inputs"]

    def names(model):
        return [pool["name"] for pool in pools_of(model, pools)]

    costs_of = context["funding"].get("chain") or {}
    levels, resets = [], []
    for name in owners:
        if name == admission_chain.MAIN:
            # Main's seat is Max, the claude provider (Main 400).
            seat = {"pools": sorted(names("claude")), "backend": "claude"}
        elif name in context["numbers"]:
            seat = admission_chain.seat(os.path.join(
                inputs["sessions"],
                "foreman-%d.session.json" % context["numbers"][name]), names)
        else:
            seat = None
        tokens = (costs_of.get(name) or {}).get("tokens_per_job")
        price = (admission_chain.points_per_job(
            tokens, seat["pools"], context["rates"]) if seat else None)
        levels.append({"owner": name, "points_per_job": price, "seat": seat})
        for pool, points in (price or {}).items():
            if points > 0 and pool in context["latest"]:
                resets.append(parse_time(context["latest"][pool]["resets"]))
    return levels, resets


def _leaf_supply(model, resets, context):
    """The measured worker cost per pool of `model`, the jobs its joint
    pools supply before the earliest of `resets` (None when unknown) and
    the reason it is unknown."""
    pools, ledger = context["pools"], context["ledger"]
    samples = [row for row in context["funding"].get("samples") or []
               if isinstance(row, dict) and row.get("model") == model]
    costs = {}
    for row in samples:
        for pool, points in (row.get("worker_costs") or {}).items():
            costs[pool] = max(costs.get(pool, 0), points)
    service = max((row.get("worker_service_seconds") or 0
                   for row in samples), default=None)
    if not resets:
        return costs, None, "no paying seat with a fresh reset"
    if not samples:
        return costs, None, "no measured worker cost for " + model
    supply = dependencies.joint_supply(
        pools_of(model, pools), context["history"], costs, context["now"],
        min(resets), service, stale_after=STALE,
        held={pool["name"]: ledger.reserved(pool["name"]) for pool in pools})
    return costs, supply["units"], supply.get("reason")


def reserved_decision(ledger, pools, history, job, running, queued, now,
                      key, owner, provider, supplied_bound, pacing=None,
                      holder=None, hold_slots=False):
    """Check and reserve every charged pool in the caller's one transaction.

    Main 376: use an explicit envelope, then the measured pool/kind maximum.
    Missing both is reported as cost unbounded, not an admission refusal.
    `hold_slots` is Ledger.reserve's: the key holds its pools' slots.
    """
    ledger.reconcile(now)
    charges = {}
    bounds = {}
    sources = {}
    job_kind = job.get("job_kind", DEFAULT_JOB_KIND)
    for pool in pools:
        price = _price_pool(ledger, pool, history, job, now, key, owner,
                            provider, supplied_bound)
        if price is None:
            continue
        bound, source, charge = price
        bounds[pool["name"]] = bound
        if source is not None:
            sources[pool["name"]] = source
        if charge is not None:
            charges[pool["name"]] = charge
    ledger.reconcile(now, job.get("cost_measurements"))
    ledger.check_identity(key, owner, provider, charges)
    held, holders = _chain_holds(ledger, history, job, now)
    priced = dict(job, cost_bounds=bounds, reserved_points={
        pool["name"]: ledger.reserved(pool["name"], excluding=key)
        for pool in pools})
    for pool in pools:
        decision = admit(pool, history, priced, running, queued, now,
                         pacing=pacing)
        if not decision.admitted:
            return decision
        if pool["name"] in bounds:
            decision = _headroom_decision(pool, history, priced, held,
                                          holders, now)
            if not decision.admitted:
                return decision
    for name, bound in bounds.items():
        if bound is None:
            reason = (job.get("measurement_note")
                      or "no measured pool/job-kind maximum")
            ledger.cost_unbounded(
                key, name, owner, provider, job_kind, now, reason)
    ledger.reserve(key, owner, provider, charges, now, sources,
                   slot_pools=[pool["name"] for pool in pools], holder=holder,
                   hold_slots=hold_slots)
    return Decision(True, "admitted")


def seated_turn(job):
    """The seat of `job` when it is a coordinator's turn, else None."""
    if job.get("job_kind", DEFAULT_JOB_KIND).startswith(TURN_KIND_PREFIX):
        return job.get("seat_owner") or None
    return None


def _record_dispatch(ledger, pools, history, priced, now, key, pacing):
    """Record what the admitted job `key` tells the dispatching turns
    (F1263; formal/admission_dispatch_pace.tla:Start, Launch).

    A launch that names its turn (job["dispatching_turn"]) and draws a
    chained pool that turn does not draw itself feeds every pool of the
    turn's coordinator (Ledger.fed); one on the seat alone feeds nothing.
    A coordinator's turn judged by check (job["dispatch_pools"] set) is
    recorded as an open turn of its seat with the pools it draws
    (Ledger.seat_turn), exempt for the first of its dispatch pools when
    the pace line would have refused it without them; one admitted under
    its line holds no slot. A turn whose drainer is not known
    (job["turn_holder"] None) is recorded as none.
    """
    if priced.get("dispatching_turn"):
        ledger.fed(priced["dispatching_turn"],
                   [pool["name"] for pool in pools
                    if pool.get("chained") is True])
    seat = seated_turn(priced)
    if (seat is None or "dispatch_pools" not in priced
            or priced.get("turn_holder") is None):
        return
    exempt = None
    if priced["dispatch_pools"] and any(
            pace_refusal(pool, history, dict(priced, dispatch_pools=[]),
                         now, pacing=pacing) for pool in pools):
        exempt = priced["dispatch_pools"][0]
    ledger.seat_turn(key, seat, exempt, priced["turn_holder"],
                     [pool["name"] for pool in pools])


def _price_pool(ledger, pool, history, job, now, key, owner, provider,
                supplied_bound):
    """None: no pool charges a job anything (the quota rule reads the meter
    alone, and nothing is reserved)."""
    return None


def _chain_holds(ledger, history, job, now):
    """Nothing is held for a chain's dependent jobs: ({}, {})."""
    return {}, {}


def idle_worker_pools(ledger, pools, history, job, running, now, key,
                      blocked):
    """The worker pools of `pools` the turn `job` may pass its pace line
    for, sorted by name (F1263, F1264).

    docs/rules/process/pace-week-pools-until-planning.md has the rule and
    formal/admission_dispatch_pace.tla:Eligible the model. A pool is one
    some chain draws and the turn does not, judged with the others of
    those its chained models draw with it (co_drawn; the model's Covers).
    Each of them must be free: its slots count the `running` jobs, the
    open reservations' slots, the open turns other than `key` exempt for
    a pool drawn with it (Main's bound 1) and, for a pool the turn draws
    itself, the turn's own slot (the model's Own); with no concurrency
    limit it is free only when none holds it. The pool has room when a
    model of its chains that is not `blocked` would fit under the ceiling
    and pace line of every pool that model draws. A seat with any pool
    its exempt turn did not feed is given none (Main's bound 2, per seat
    since the F1264 outage).
    """
    seat = seated_turn(job)
    if seat is None or ledger.unfed(seat):
        return []
    probe = {}
    set_slots(ledger, key, probe, pools)
    jobs = list(running) + probe["admitted_running"]
    chained = {pool["name"]: pool for pool in pools
               if pool.get("chained") is True}
    covers = {name: co_drawn(pool, pools) for name, pool in chained.items()}
    own = job.get("draws", {})
    exempt = ledger.exempt_pools(key)

    def free(pool):
        name = pool["name"]
        # An exempt turn holds all the pools drawn with its own, the
        # turn's own pools among them (the model's Holds), and the turn
        # takes a slot of each pool it draws itself (the model's Own).
        reserved = (probe["reserved_slots"].get(name, 0)
                    + sum(1 for held in exempt
                          if name in covers.get(held, {held}))
                    + (1 if name in own else 0))
        limit = pool.get("concurrency")
        if limit is None or limit == float("inf"):
            return reserved + jobs_on(pool, jobs) == 0
        return concurrency_refusal(pool, jobs, reserved=reserved) is None

    names = []
    for name, pool in chained.items():
        if name in own or not all(free(chained[drawn]) for drawn
                                  in covers[name] & chained.keys()):
            continue
        if any(not blocked(model) and all(
                    _worker_room(ledger, drawn, history, job, now)
                    for drawn in pools_of(model, pools))
               for model in pool.get("chain_models", ())):
            names.append(name)
    return sorted(names)


def co_drawn(pool, pools):
    """The names of the pools a worker job on `pool` draws with it.

    They are the pools of `pools` that any chained model of `pool` draws,
    and `pool` (F1264; formal/admission_dispatch_pace.tla:Covers).
    """
    names = {pool["name"]}
    for model in pool.get("chain_models", ()):
        names.update(drawn["name"] for drawn in pools_of(model, pools))
    return names


def _worker_room(ledger, pool, history, job, now):
    """Whether a worker job of the turn `job` would pass `pool`'s ceiling
    and pace line: its points the pool's job_cost_bound_points, else the
    measured maximum of a job, beside the ledger's reservations there."""
    name = pool["name"]
    bound = pool.get("job_cost_bound_points")
    sample = admission_reservations.measured_maximum(
        job.get("cost_measurements"), name, DEFAULT_JOB_KIND, now)
    if bound is None and sample is not None:
        bound = sample["points"]
    worker = {"priority": job.get("priority"),
              "reserved_points": {name: ledger.reserved(name)},
              "cost_bounds": {name: bound}}
    return not (budget_refusal(pool, history, worker, now)
                or pace_refusal(pool, history, worker, now))


def _headroom_decision(pool, history, priced, held, holders, now, ceiling=None):
    """Whether the job's bound on `pool` fits under its ceiling.

    The bound is judged beside the pool's meter, the shared reservations
    and the chain holds. `ceiling`, if given, overrides the pool's own
    target (_hopeless asks against the reset's). A zero-length window has
    no ceiling, so it needs no reading (Main 485).
    """
    if pool.get("window_seconds") == 0:
        return Decision(True, "a zero-length window has no ceiling")
    name = pool["name"]
    bound = priced["cost_bounds"][name]
    rows = readings_at(history, name, now)
    if not rows or not rows[-1].get("resets"):
        raise ValueError("no quota window for " + name)
    latest = rows[-1]
    if now - parse_time(latest["when"]) > STALE:
        raise ValueError("no fresh quota meter for " + name)
    if priced.get("outage"):
        # F998: an outage's work is not held off by chain holds, and only
        # the pool itself bounds it.
        held, holders = {}, {}
        ceiling = OUTAGE_CEILING
    elif ceiling is None:
        ceiling = pool_target(pool, latest["resets"], now)
    used = (latest["used_pct"] + priced["reserved_points"][name]
            + held.get(name, 0))
    if (bound is None and used >= ceiling) or used + (bound or 0.0) > ceiling:
        because = ("" if name not in holders else
                   " (%g held for the dependent jobs of %s)" % (
                       held[name], ", ".join(sorted(holders[name]))))
        return Decision(
            False, name + " shared reservations leave no fitting "
            "headroom at ceiling" + because)
    return Decision(True, "fits")


def _judge_waiting(judge, key, entry, now):
    """Keep an unreadable job's no-answer local to that entry (F1100)."""
    try:
        return judge(key, entry, now)
    # _waiting_context rejects stored argv/queues with ValueError; its
    # read_pools/read_history/read_classes raise InputError for bad files,
    # and running_models raises OSError when it cannot list proc_root.
    except (ValueError, OSError, InputError) as error:
        return {"job": {},
                "error": "%s: %s" % (type(error).__name__, error)}


# The outcomes of _judge_entry (formal/admission_waiting_set.tla:WalkStep).
FITS = "fits"
WAITS = "waits"
NO_ANSWER = "no answer"
# An entry's outcome, the reason it does not fit (None if it fits), and
# the pools it holds from later work hard (hard) and against paced work
# only (paced).
Judgement = collections.namedtuple("Judgement", "outcome reason hard paced")


def started_keys(proc_root):
    """The --reservation-id keys of the foreman jobs running in
    `proc_root`: started work, which release_dead keeps (F1202).

    The caller's own pid is not excluded, and need not be: a caller that
    is a foreman carrying --reservation-id K is K's started job, so its
    key is rightly kept; any other caller carries no key.
    """
    started = {}
    running_models(proc_root, (), started=started)
    return set(started)


def decide(ledger, judge, now, holder=None, proc_root="/proc", walked=None,
           joined_key=None):
    """Reserve fit waiting work in rank/arrival order in the caller's lock.

    Implements formal/admission_waiting_set.tla:WalkStep, judging each
    entry with _judge_entry. `judge(key, entry, now)` supplies a dict of
    job, pools, history, running, queued, owner, provider and bound (the
    reserved_decision inputs), optionally mark (a model mark's reason) or
    refusal (any other refusal before the pools are judged, which is no
    answer). The judge must not reserve. Whether an entry has an answer
    (_no_answer) is judged once, before the walk, and an entry without
    one walks last, after every entry with one, whatever its rank. If
    `walked` is given, decide appends every waiting id to it in walk
    order. With `joined_key`, a join's key, only that entry keeps
    `holder`; the others the walk reserves are left unclaimed
    (Ledger.unclaim), for the next decide's caller to claim and start
    (F1202). A turn's reservation is left unclaimed too, but for a join
    of the turn itself: its drainer starts it (F1100). Until then they
    hold their slots and charges, which no holder check releases.

    Returns (reserved ids, ordered mapping of waiting ids to reasons).
    """
    ledger.release_dead(proc_root, lambda: started_keys(proc_root))
    work = []
    for key, entry in ledger.waiting().items():
        context = _judge_waiting(judge, key, entry, now)
        detail = _no_answer(ledger, key, context, now, holder)
        # No answer cannot be admitted, so it walks after all answered
        # work, of any rank, and holds no pool ahead of it.
        last = detail is not None
        rank = (0 if last
                else admission_policy.inherited(context["job"], now)[0])
        work.append(((last, rank, entry["arrival"]), key, entry, context,
                     detail))
    work.sort(key=lambda item: item[0])
    if walked is not None:
        walked.extend(item[1] for item in work)
    blk, pblk, reserved, reasons = {}, {}, [], {}
    for _, key, entry, context, detail in work:
        judgement = _judge_entry(
            ledger, key, context, now, blk, pblk, holder, detail)
        if judgement.outcome == FITS or key == joined_key:
            # A waiting entry is logged when it joins and when it is
            # served, not at every walk that leaves it waiting.
            record_decision(decision_row(
                now, judgement.outcome == FITS, judgement.reason,
                context.get("job", {}), context.get("owner"),
                context.get("pools", ()), context.get("history", ())))
        if judgement.outcome == FITS:
            # Ledger.reserve owns removal from the waiting set, atomically
            # with the slot and charge reservation.
            reserved.append(key)
            continue
        reasons[key] = judgement.reason
        _block_waiting(key, judgement.hard, blk)
        _block_waiting(key, judgement.paced, pblk)
    for key in reserved:
        # A turn's reservation is unclaimed: its drainer starts it.
        entry = ledger.body["reservations"][key]
        if key != joined_key and (
                joined_key is not None
                or admission_reservations.is_turn(entry)):
            ledger.unclaim(key)
    return reserved, reasons


def _block_waiting(key, pools, blocked):
    """Retain the earliest blocker on each pool for this walk."""
    for pool in pools:
        blocked.setdefault(pool, key)


def _judge_entry(ledger, key, context, now, blk, pblk, holder, detail):
    """Judge one waiting entry: it fits, waits, or has no answer.

    The one judgement of an entry, at a join, in decide's walk and in
    waiting's (formal/admission_waiting_set.tla:WalkStep). An entry with no
    answer (`detail`, its _no_answer in `ledger` before the walk) is never
    admitted and holds no pool (russ, 2026-11-21: a job that cannot run
    holds no quota); the model has no such entry. A marked entry waits
    holding nothing. Any other entry fits, reserving in `ledger`, or
    waits: holding nothing if hopeless (Hopeless, whose Blocks is {}),
    else its pools (PoolsOf), hard or against paced work only. `blk` and
    `pblk` map a pool to the entry already holding it hard and paced.
    """
    pools = [pool["name"] for pool in context.get("pools", ())]
    if detail is not None:
        return Judgement(NO_ANSWER, "no answer: " + detail, [], [])
    if context.get("mark"):
        return Judgement(WAITS, context["mark"], [], [])
    decision, hard, hopeless = _waiting_decision(
        ledger, key, context, now, pools, blk, pblk, holder)
    if decision.admitted:
        return Judgement(FITS, None, [], [])
    return Judgement(WAITS, decision.reason, [], [])


def _waiting_decision(ledger, key, context, now, pools, blk, pblk, holder):
    """Judge the entry by the reservation predicate alone: nothing waits
    behind another entry, and nothing is hopeless."""
    decision = _capacity_decision(ledger, key, context, now, holder=holder)
    return decision, False, False


def _passes_pace_hold(pool, job):
    """Whether `job` passes another entry's paced hold on `pool`.

    The exemption is the job's own, as the model's Exempt is the entry's
    (formal/admission_waiting_set.tla:WalkStep): an outage's work (admit
    never paces it), or a claim the class gate exempts. The pool only
    picks the gate: claim_pace_exempt on the API credit, as
    credit_pace_refusal's pace_exempt asks, and claim_week_pace_exempt
    elsewhere, as pace_refusal's week_pace_exempt asks. Neither is asked
    about the pool itself, so a pool no chain draws exempts no job by
    itself; only an outage's work or an exempt claim passes the hold of an
    entry that draws it.
    """
    if job.get("outage"):
        return True
    if funds_api(pool):
        return claim_pace_exempt(job)
    return claim_week_pace_exempt(job)


def _no_answer(ledger, key, context, now, holder=None):
    """Why an entry has no answer about capacity, or None.

    A context the judge could not build or a refusal before the pools
    (_judged_pools) has none. Otherwise every pool is asked, past a model
    mark and past a pool that has no answer (_pool_answers), and then the
    capacity predicate and Hopeless must answer on a copy of the ledger;
    reserved_decision would return at the first pool that refuses. The
    predicate is asked with pacing off too when it refuses, as
    _waiting_decision asks it. An id still reserved cannot join
    (formal/admission_waiting_set.tla:Request joins an absent entry).
    Changes nothing.
    """
    if "error" in context:
        return context["error"]
    if context.get("refusal"):
        return context["refusal"]
    probe = admission_reservations.Ledger(copy.deepcopy(ledger.body))
    problems = []
    if key in ledger.body["reservations"]:
        problems.append("ValueError: waiting id already reserved")
    for pool in context["pools"]:
        try:
            _pool_answers(probe, key, context, pool, now)
        except ValueError as error:
            problems.append("ValueError: %s" % error)
    if not problems:
        try:
            if not _capacity_decision(
                    probe, key, context, now, holder=holder).admitted:
                _capacity_decision(
                    admission_reservations.Ledger(copy.deepcopy(ledger.body)),
                    key, context, now, pacing=False, holder=holder)
            _hopeless(ledger, key, context, now)
        # _price_pool/_headroom_decision reject invalid bounds and meters
        # (read_pools refuses a bad window length before);
        # Ledger.check_identity rejects conflicting stored work.
        except ValueError as error:
            problems.append("ValueError: %s" % error)
    return "; ".join(problems) or None


def _pool_answers(ledger, key, context, pool, now):
    """Raise ValueError unless `pool` can answer for the entry.

    A pool answers with a concurrency limit that is a count
    (concurrency_is_count), readable readings and a price, and on a priced
    pool with a window a fresh reading at or before `now` that names its
    reset; a zero-length window needs no reading. read_pools has refused a
    window_seconds that is not a number of seconds at least 0.

    admit refuses a missing meter or a limit that is not a count, which is
    no answer about capacity.
    """
    name = pool["name"]
    limit = pool.get("concurrency")
    if limit is not None and not concurrency_is_count(limit):
        raise ValueError("invalid concurrency limit for " + name)
    window = pool.get("window_seconds")
    rows = readings_at(context["history"], name, now)
    price = _price_pool(
        ledger, pool, context["history"], context["job"], now, key,
        context["owner"], context["provider"], context["bound"])
    if price is None or window == 0:
        return
    if not rows or not rows[-1].get("resets"):
        raise ValueError("no quota window for " + name)
    if now - parse_time(rows[-1]["when"]) > STALE:
        raise ValueError("no fresh quota meter for " + name)


def _settle(ledger, context, now):
    """Bring the ledger to `now`, as check does before it judges.

    Records each pool's latest reading at or before `now` that names a
    reset, and expires or releases the charges they cover
    (reserved_decision). A pool whose readings cannot be read or observed
    is left for _no_answer to report.
    """
    for pool in context["pools"]:
        try:
            rows = readings_at(context["history"], pool["name"], now)
            if rows and rows[-1].get("resets"):
                ledger.observe(pool["name"], rows[-1])
        except ValueError:
            continue
    ledger.reconcile(now, context["job"].get("cost_measurements"))


def set_slots(ledger, key, job, pools, own=None):
    """Record on `job` the slots the set's open reservations hold.

    It writes job["reserved_slots"] and job["screen_slots"], each a count
    by pool name, of the reservations of `ledger` on `pools`, the pool
    dicts judged. Every open reservation but `key`'s, and but those whose
    holder is `own` (the asking foreman's identity, pid and start time:
    its own keys, of its other models), holds a slot on its slot pools,
    counted once with the job it started (formal/admission_waiting_set.tla:
    Start, Slot): the foreman that carries its --reservation-id
    (job["started_jobs"]), or the one that is its holder, a join admitted
    at once or a check's run with --hold-slot (job["started_holders"]).
    concurrency_refusal counts a running
    process by its provider, so the slot it reads (reserved_slots) is
    dropped on a pool of the started job's provider; screen_refusal counts
    a running screen on a pool it draws, so the slot it reads
    (screen_slots) is dropped there when the started job is a screen.
    It writes job["admitted_running"] too, the models of each started
    job, once per process: the processes concurrency_refusal counts; and
    job["running_screens"], those of the started jobs that are screens:
    the ones screen_refusal counts. A foreman process that holds and
    carries no open reservation, one not yet admitted or deferring, holds
    no slot and no screen's place (formal/admission_one_slot.tla, F1241,
    F1260).
    """
    started = job.get("started_jobs", {})
    holders = job.get("started_holders", {})
    by_name = {pool["name"]: pool for pool in pools}
    slots, screens, admitted, seen = {}, {}, [], set()
    running_screens = []
    own_identity = admission_reservations.holder_identity(own)
    for other, reservation in ledger.body["reservations"].items():
        holder = admission_reservations.holder_identity(
            reservation.get("holder"))
        if (other == key or reservation.get("completed_at")
                or (own_identity is not None and holder == own_identity)):
            continue
        run = started.get(other) or holders.get(holder)
        if run and id(run) not in seen:
            seen.add(id(run))
            admitted.append(list(run.entries))
            if run.screen:
                running_screens.append(list(run.entries))
        for name in reservation.get("slot_pools", []):
            pool = by_name.get(name)
            if not (run and pool and _runs_on_provider(pool, run)):
                slots[name] = slots.get(name, 0) + 1
            if not (run and pool and run.screen and any(
                    pools_of(entry, [pool]) for entry in run.entries)):
                screens[name] = screens.get(name, 0) + 1
    job["reserved_slots"] = slots
    job["screen_slots"] = screens
    job["admitted_running"] = admitted
    job["running_screens"] = running_screens


def _capacity_decision(ledger, key, context, now, pacing=None, holder=None):
    """Run the reservation predicate on the entry's pools.

    With the slots the set's other reservations hold (set_slots)."""
    ledger.reconcile(now, context["job"].get("cost_measurements"))
    job = dict(context["job"])
    set_slots(ledger, key, job, context["pools"])
    return reserved_decision(
        ledger, context["pools"], context["history"], job,
        list(context["running"]) + job["admitted_running"],
        context["queued"], now, key,
        context["owner"], context["provider"], context["bound"],
        pacing=pacing, holder=holder)


def _runs_on_provider(pool, run):
    """Whether StartedJob `run` has a model of one of `pool`'s providers."""
    providers = {name.lower() for name in pool.get("providers", ())}
    return any(provider_of(entry) in providers for entry in run.entries)


def _hopeless(ledger, key, context, now):
    """Whether no reset lets the entry fit.

    formal/admission_waiting_set.tla:Hopeless: a pool whose concurrency
    limit is 0 never frees a slot, and this window's reading and bound
    exceeding a reset ceiling never fit. Hopeless uses no held charges or
    running slots, but does not zero the window's reading. In particular the
    current pace line cannot make work hopeless (PacedNeverHopeless).
    """
    probe = admission_reservations.Ledger(copy.deepcopy(ledger.body))
    for pool in context["pools"]:
        limit = pool.get("concurrency")
        # Check the type before comparing: False == 0, so a bool limit is
        # no answer.
        if concurrency_is_count(limit) and limit == 0:
            return True
        if pool.get("window_seconds") == 0:
            continue
        # The readers below take a history; this one holds only the
        # readings taken by now.
        taken = readings_at(context["history"], pool["name"], now)
        if (not taken or not taken[-1].get("resets")
                or now - parse_time(taken[-1]["when"]) > STALE):
            continue
        price = _price_pool(
            probe, pool, taken, context["job"], now, key,
            context["owner"], context["provider"], context["bound"])
        if price is None:
            continue
        latest = taken[-1]
        ceiling = (OUTAGE_CEILING if context["job"].get("outage") else
                   pool_target(pool, latest["resets"],
                               parse_time(latest["resets"])))
        priced = dict(context["job"], cost_bounds={pool["name"]: price[0]},
                      reserved_points={pool["name"]: 0})
        if (budget_refusal(pool, taken, priced, now, ceiling)
                or not _headroom_decision(
                    pool, taken, priced, {}, {}, now,
                    ceiling=ceiling).admitted):
            return True
    return False


def _waiting_context(key, entry, now, stderr, proc_root=None, exclude_pids=()):
    """Re-read a stored check at event time, not at its original --now."""
    try:
        args = _parse(entry["argv"])
    except SystemExit as error:
        raise ValueError("invalid stored check arguments") from error
    pools = read_pools(args.pools)
    mark_chained(pools, model_chain.chains_path(args.chains, os.environ),
                 stderr)
    pools, history = judged_windows(pools, read_history(args.history), now)
    cls = (class_of(args.coordinator, read_classes(args.classes))
           if args.coordinator else None)
    job = _check_job(args, pools, cls, now)
    job["id"] = key
    queued = _stored_queue(args.queued) + job.pop("queued_from_sessions")
    running = _stored_running(args, job, proc_root, exclude_pids)
    # A mark still leaves the entry in the set with its place and pools.
    # _judged_pools owns the mark and API-ledger checks and their
    # diagnostics.
    diagnostics = io.StringIO()
    status, selected, label, provider = _judged_pools(
        args, pools, now, diagnostics)
    if selected is None:
        selected, label, provider = (
            _model_job(args.model, pools) if args.model else
            ([pool for pool in pools if pool["name"] == args.pool],
             args.pool, provider_of(args.pool)))
    return {"job": job, "pools": selected, "history": history,
            "running": running, "queued": queued,
            "owner": args.reservation_owner or args.coordinator or label,
            "provider": provider, "bound": args.cost_bound_points,
            "mark" if status == 1 else "refusal": (
                _refusal_detail(diagnostics.getvalue())
                if status is not None else None)}


def _stored_queue(text):
    """Parse a stored check's --queued, or raise ValueError.

    The queue is a list of objects, each with a pool name and a numeric
    priority.
    """
    queued = json.loads(text)
    if not isinstance(queued, list) or not all(
            isinstance(item, dict) and isinstance(item.get("pool"), str)
            and isinstance(item.get("priority"), (int, float))
            for item in queued):
        raise ValueError("invalid waiting queue")
    return queued


def _stored_running(args, job, proc_root, exclude_pids):
    """List the models running now for a stored check.

    They are its --running; the foremen `proc_root` (or its
    --running-from-proc) shows are recorded on `job` as the started jobs
    and count only through the reservations they hold or carry, as running
    jobs and as screens (set_slots).
    """
    running = list(args.running)
    proc_root = proc_root or args.running_from_proc
    if proc_root:
        exclude = {os.getpid(), *args.exclude_pid, *exclude_pids}
        started, holders = {}, {}
        running_models(proc_root, exclude, started=started, holders=holders)
        job["started_jobs"] = started
        job["started_holders"] = holders
    return running


def _refusal_detail(text):
    """A refusal _judged_pools printed, as an entry's reason.

    _judge_entry says "no answer: " before a refusal, so the detail drops
    each refusal's own "admission: " and ", which is no answer: refused".
    A job of several models may print a reason for each; they are joined
    with "; " into one line.
    """
    return "; ".join(
        line.strip().removeprefix("admission: ").removesuffix(
            ", which is no answer: refused")
        for line in text.strip().splitlines())


def _set_command(args, stdout, stderr, replay):
    """Decide or cancel under the lock; list by decide's walk unwritten.

    `waiting` runs decide's walk on a ledger that is never written back,
    and prints the walk's order and reasons. `replay` is main's parsed
    --now, or None.
    """
    try:
        path = expand(args.reservations)
        if args.command == "cancel":
            # The caller is this process's parent, as a check's holder is.
            # One that has gone holds nothing (Ledger.withdraw).
            holder = admission_reservations.live_holder(
                os.getppid(), args.running_from_proc or "/proc")
            with admission_reservations.transaction(path) as ledger:
                done = ledger.withdraw(args.id, holder, _now(replay))
            if done == "held":
                print("admission: entry %s is reserved by another process, "
                      "which starts it" % args.id, file=stderr)
                return HELD
            if done == "served":
                print("admission: entry %s was served by a decision: its "
                      "reservation has gone since" % args.id, file=stderr)
                return SERVED
            if done == "removed":
                return 0
            print("admission: entry %s is gone: not waiting, reserved or "
                  "served" % args.id, file=stderr)
            return 1

        def judge(key, entry, now):
            return _waiting_context(
                key, entry, now, stderr, args.running_from_proc)

        proc_root = args.running_from_proc or "/proc"
        if args.command == "waiting":
            _list_waiting(path, judge, _now(replay), proc_root, stdout)
            return 0
        with admission_reservations.transaction(path) as ledger:
            if args.event == "start-failed":
                if not args.reservation_id:
                    raise ValueError("start-failed requires --reservation-id")
                failed = ledger.body["reservations"].get(args.reservation_id)
                if failed is not None and admission_reservations.is_turn(
                        failed):
                    # Its drainer's, which may be running on it (F1100);
                    # the starter sends this for a key it could not read.
                    print("admission: entry %s is a turn's, left to its "
                          "drainer" % args.reservation_id, file=stderr)
                else:
                    ledger.fail(args.reservation_id)
            holder = admission_reservations.process_holder(
                os.getppid(), proc_root)
            # The work a join's walk reserved for others is this caller's
            # to start now (F1202), as is what this walk reserves.
            claimed = ledger.claim(holder)
            reserved, _ = decide(ledger, judge, _now(replay), holder, proc_root)
            reserved = claimed + reserved
        print("admission: decide event %s" % args.event, file=stderr)
        for key in reserved:
            print("reserved: " + key, file=stdout)
        return 0
    except (OSError, ValueError, KeyError, TypeError, InputError) as error:
        print("admission: waiting set gave no answer (%s: %s)" % (
            type(error).__name__, error), file=stderr)
        return NOT_CAPACITY


def _list_waiting(path, judge, now, proc_root, stdout):
    """Print decide's walk of the ledger at `path`, never written back.

    Each waiting id is printed in walk order with its kind and reason.
    """
    ledger = admission_reservations.read(path)
    entries = copy.deepcopy(ledger.waiting())
    holder = admission_reservations.process_holder(os.getppid(), proc_root)
    walked = []
    _, reasons = decide(ledger, judge, now, holder, proc_root, walked)
    for key in walked:
        print("waiting: %s (%s): %s" % (
            key, entries[key]["kind"], reasons.get(key, "fits now")),
            file=stdout)


def _waiting_argv(argv, key):
    """Store re-judgeable check flags, never a frozen time or recursive join.

    The launch object is kept beside them, on the entry, not in them.
    """
    result = []
    skip = False
    for arg in argv:
        if skip:
            skip = False
            continue
        name, equals, _ = arg.partition("=")
        if name in ("--now", "--reservation-id", "--exclude-pid", "--launch"):
            skip = not equals
        elif name != "--join-set":
            result.append(arg)
    return result + ["--reservation-id=" + key]


class _JoinRefused(Exception):
    """A join that has no answer (_judge_entry): nothing is written."""


def _prepare_join(ledger, key, context, now, holder, proc_root):
    """Settle `ledger` for the join of `key`, or raise _JoinRefused.

    _JoinRefused means the join has no answer. A dead holder's or an expired
    reservation's id is free again before the join reuses it. The judgement
    is on a copy, so a join with no answer fails before anything is written;
    only an entry already stored waits without one.
    """
    if "error" not in context:
        ledger.release_dead(proc_root, lambda: started_keys(proc_root))
        _settle(ledger, context, now)
    probe = admission_reservations.Ledger(copy.deepcopy(ledger.body))
    judgement = _judge_entry(
        probe, key, context, now, {}, {}, holder,
        _no_answer(probe, key, context, now, holder))
    if judgement.outcome == NO_ANSWER:
        raise _JoinRefused(judgement.reason)


def _join_check(args, argv, stdout, stderr, replay, launch=None):
    """Make Request's join and full-set decision one ledger transaction.

    `launch` is the launch object of --launch, already checked.
    """
    key = args.reservation_id or str(uuid.uuid4())
    stored = _waiting_argv(argv, key)
    proc_root = args.running_from_proc or "/proc"

    def judge(entry_id, entry, at):
        return _waiting_context(entry_id, entry, at, stderr,
                                exclude_pids=args.exclude_pid)

    try:
        with admission_reservations.transaction(
                expand(args.reservations)) as ledger:
            now = _now(replay)
            holder = admission_reservations.process_holder(
                os.getppid(), proc_root)
            context = _judge_waiting(judge, key, {"argv": stored}, now)
            _prepare_join(ledger, key, context, now, holder, proc_root)
            kind = "turn" if args.turn else "launch"
            ledger.join(key, args.coordinator or context["owner"], kind,
                        [pool["name"] for pool in context["pools"]],
                        stored, now, launch=launch)
            reserved, reasons = decide(ledger, judge, now, holder, proc_root,
                                       joined_key=key)
        if key not in reserved:
            print("admission: waiting as entry %s: %s" % (
                key, reasons[key]), file=stderr)
            return 1
        for line in _admitted_lines(args):
            print(line, file=stdout)
        print("reservation: " + key, file=stdout)
        return 0
    except _JoinRefused as refusal:
        print("admission: %s" % refusal, file=stderr)
        return NOT_CAPACITY
    except (OSError, ValueError, KeyError, TypeError, InputError) as error:
        print("admission: waiting set gave no answer (%s: %s)" % (
            type(error).__name__, error), file=stderr)
        return NOT_CAPACITY


def reservation_report(path, now, stdout, stderr):
    """Print the ledger as an expiry pass at `now` leaves it, writing nothing.

    The next check's own reconcile does the expiry (F1053).
    """
    try:
        ledger = admission_reservations.read(path)
        ledger.reconcile(now)
        report = ledger.report(now)
        print(json.dumps(report, allow_nan=False, sort_keys=True), file=stdout)
        return 0
    except (OSError, ValueError, KeyError, TypeError) as error:
        print("admission: reservation report gave no answer (%s)" %
              type(error).__name__, file=stderr)
        return NOT_CAPACITY


# The exit of a refusal that is not a pool being full: a file that cannot be
# read, a poisoned ledger, an api/ model of no pool. Exit 1 is a pool full.
NOT_CAPACITY = 3

# cancel's exit when another process holds the entry's open reservation and
# starts it: the entry is left.
HELD = 4

# cancel's exit when a decision reserved the entry and its reservation has
# gone since (a failed start, its holder's end, completion)
# (formal/admission_join_withdraw.tla, Variant "tombstone").
SERVED = 5


def main(argv, stdout=sys.stdout, stderr=sys.stderr):
    args = _parse(argv)
    try:
        replay = parse_time(args.now) if args.now is not None else None
    except ValueError as error:
        print("admission: cannot read --now (%s), which is no answer: "
              "refused" % error, file=stderr)
        return NOT_CAPACITY
    if args.command in ("decide", "waiting", "cancel"):
        return _set_command(args, stdout, stderr, replay)
    if args.command == "check" and args.launch is not None:
        if not args.join_set:
            print("admission: --launch needs --join-set", file=stderr)
            return NOT_CAPACITY
        try:
            launch = json.loads(args.launch)
            admission_reservations.check_launch(launch)
        except ValueError as error:
            print("admission: --launch is no launch object (%s)" % error,
                  file=stderr)
            return NOT_CAPACITY
        return _join_check(args, argv, stdout, stderr, replay, launch)
    if args.command == "check" and args.join_set:
        return _join_check(args, argv, stdout, stderr, replay)
    if args.command == "reservation-complete":
        return _complete(args, stderr, replay)
    if args.command == "reservation-failed":
        return _fail(args, stderr)
    if args.command == "reservation-hold":
        return _hold(args, stderr)
    if args.command == "reservation-report":
        return reservation_report(
            expand(args.reservations), _now(replay), stdout, stderr)
    if args.command == "measure":
        return _measure(args, stderr, replay)
    return _check(args, stdout, stderr, replay)


def _now(replay):
    """Return `replay`, the time `main` read from --now, or the time now."""
    if replay is not None:
        return replay
    return datetime.datetime.now(datetime.timezone.utc)


def _parser():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0],
                                     allow_abbrev=False)
    sub = parser.add_subparsers(
        dest="command", required=True,
        parser_class=lambda **kwargs: argparse.ArgumentParser(
            **kwargs, allow_abbrev=False))
    check = sub.add_parser("check", help="may this job start now")
    _check_flags(check)
    check.add_argument("--join-set", action="store_true",
                       help="join and decide the waiting set atomically")
    check.add_argument("--launch", default=None, metavar="JSON",
                       help="with --join-set, what the launch's starter "
                       "needs to start it "
                       "(admission_reservations.check_launch)")
    decide_command = sub.add_parser("decide", help="reserve fit waiting work")
    decide_command.add_argument(
        "--event", choices=("reading", "run-end", "cancel", "start-failed",
                            "reset-token", "request"), default="reading")
    decide_command.add_argument("--reservation-id", default=None,
                                help="the reservation whose start failed")
    decide_command.add_argument("--running-from-proc", default=None,
                                metavar="ROOT",
                                help="process holders and running jobs")
    waiting = sub.add_parser("waiting", help="read-only waiting-set view")
    waiting.add_argument("--running-from-proc", default=None, metavar="ROOT",
                         help="process holders and running jobs")
    cancel = sub.add_parser(
        "cancel", help="remove waiting work, or its reservation no other "
        "process holds")
    cancel.add_argument("id")
    cancel.add_argument("--running-from-proc", default=None, metavar="ROOT",
                        help="the caller's process")
    for command in (decide_command, waiting, cancel):
        command.add_argument("--reservations", default=DEFAULT_RESERVATIONS)
        command.add_argument("--now", default=None)
    complete = sub.add_parser("reservation-complete")
    complete.add_argument("--reservation-id", required=True)
    complete.add_argument("--now", default=None)
    failed = sub.add_parser(
        "reservation-failed", help="release the reservations of a job that "
        "will not start")
    failed.add_argument("--reservation-id", action="append", required=True)
    failed.add_argument("--now", default=None)
    hold = sub.add_parser(
        "reservation-hold", help="make the caller the holder of its open "
        "reservation")
    hold.add_argument("--reservation-id", required=True)
    hold.add_argument("--running-from-proc", default=None, metavar="ROOT",
                      help="the caller's process")
    hold.add_argument("--now", default=None)
    for command in (check, sub.add_parser("reservation-report"), complete,
                    failed, hold):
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
    return parser


def _check_flags(check):
    which = check.add_mutually_exclusive_group(required=True)
    which.add_argument("--pool", help="the pool to judge the job by")
    which.add_argument("--model", action="append",
                       help="the job's model; its provider's pools judge "
                       "it; repeatable: a job of several models is one "
                       "entry, charged on each pool once per model drawing "
                       "it")
    check.add_argument("--priority", type=int, required=True)
    check.add_argument("--queued-at", default="")
    check.add_argument("--running", action="append", default=[],
                       help="a running job's provider or model; repeatable")
    check.add_argument("--exclude-pid", type=int, action="append",
                       default=[], help="a pid not to count: the calling "
                       "foreman's own; repeatable")
    check.add_argument("--running-from-proc", default=None, metavar="ROOT",
                       help="read the foremen in ROOT (/proc): each counts "
                       "through the open reservation it holds or carries")
    check.add_argument("--hold-slot", action="store_true",
                       help="the caller is a foreman whose run may not "
                       "wait: its reservation holds the job's slots, its "
                       "holder this process's parent (F1241)")
    check.add_argument("--queued", default="[]",
                       help="JSON list of {pool, priority, queued_at}")
    check.add_argument("--pools", default=os.environ.get(
        "DCFS_POOLS", DEFAULT_POOLS))
    check.add_argument("--history", default=DEFAULT_HISTORY)
    check.add_argument("--now", default=None)
    check.add_argument("--availability", default=None,
                       help="the model_chain marks file (default: as "
                       "model_chain.py)")
    check.add_argument("--chains", default=None,
                       help="the chain file whose entries' pools are paced "
                       "and not held to one screen at a time; unreadable, "
                       "every pool is both (default: as model_chain.py)")
    check.add_argument("--turn", choices=("cold", "warm"), default=None,
                       help="the job is a coordinator's turn, warm inside "
                       "its cache lease or cold: the default --job-kind")
    check.add_argument("--deciding", action="store_true",
                       help="the job is a deciding review")
    check.add_argument("--coordinator", default=None, metavar="NAME",
                       help="fallback priority from the coordinator class; "
                       "never a budget share or admission exemption")
    check.add_argument("--dispatching-turn", default=None, metavar="KEY",
                       help="the reservation of the coordinator turn that "
                       "launched this job (DCFS_TURN_RESERVATION): its "
                       "pools feed that turn's coordinator (F1263)")
    check.add_argument("--classes", default=DEFAULT_CLASSES)
    check.add_argument("--api-ledger", default=api_credit.LEDGER,
                       help="the Anthropic API credit ledger whose poison "
                        "marker bars api/ jobs")
    check.add_argument("--cost-bound-points", type=float, default=None,
                       help="whole-job envelope per pool; otherwise "
                       "use its job_cost_bound_points config, never a rate "
                        "estimate")
    check.add_argument("--job-kind", default=None,
                       help="work kind for cost samples; defaults to %s or "
                       "%scold or %swarm, not a coordinator identity"
                       % (DEFAULT_JOB_KIND, TURN_KIND_PREFIX, TURN_KIND_PREFIX))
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


def _complete(args, stderr, replay):
    now = _now(replay)
    try:
        path = expand(args.reservations)
        with admission_reservations.transaction(path) as ledger:
            ledger.complete(args.reservation_id, now)
    except (OSError, ValueError, KeyError, TypeError) as error:
        print("admission: completion not recorded (%s)" %
              type(error).__name__, file=stderr)
        return NOT_CAPACITY
    return 0


def _fail(args, stderr):
    """formal/admission_waiting_set.tla:Fail as an event (F1226): release
    the reservations of a job that will not start, in one transaction. It
    claims and walks nothing, so no process that is about to exit becomes
    a holder. The freed room is claimed by the next Decide, on any of its
    events (a reading, a run's end, a cancel, a request); the starter of
    docs/plan/notes/f1100-waiting-set.md will send one on the release
    itself. Its time is not read: --now is taken, as by the other
    subcommands, and changes nothing.
    """
    try:
        path = expand(args.reservations)
        if path is None:
            raise ValueError("no reservation ledger path")
        with admission_reservations.transaction(path) as ledger:
            for key in args.reservation_id:
                ledger.fail(key)
    except (OSError, ValueError, KeyError, TypeError) as error:
        print("admission: release not recorded (%s: %s)" % (
            type(error).__name__, error), file=stderr)
        return NOT_CAPACITY
    return 0


def _hold(args, stderr):
    """Makes the caller the holder of its open reservation.

    It is formal/admission_holder_release.tla:Stamp as an event, in one
    transaction. The caller is this process's parent, as a join's holder
    is: the foreman the starter started, which stamps itself before it
    starts its detached run, so the starter's death leaves the key a live
    holder. A key that is completed or gone is refused, exit 1, so that
    foreman starts nothing.
    """
    try:
        path = expand(args.reservations)
        if path is None:
            raise ValueError("no reservation ledger path")
        holder = admission_reservations.process_holder(
            os.getppid(), args.running_from_proc or "/proc")
        with admission_reservations.transaction(path) as ledger:
            held = ledger.hold(args.reservation_id, holder)
    except (OSError, ValueError, KeyError, TypeError) as error:
        print("admission: hold not recorded (%s: %s)" % (
            type(error).__name__, error), file=stderr)
        return NOT_CAPACITY
    if not held:
        print("admission: reservation %s is not held open: no job may start "
              "on it" % args.reservation_id, file=stderr)
        return 1
    return 0


def _measure(args, stderr, replay):
    now = _now(replay)
    try:
        pools = read_pools(args.pools)
        history = read_history(args.history)
        body = _measured_costs(args, pools, history, now)
        coverage = _coverage(args, pools, now)
        if coverage:
            body["coverage"] = coverage
        admission_reservations.write(expand(args.out), body)
    except (OSError, ValueError, InputError) as error:
        print("admission: no measurements written (%s: %s)"
              % (type(error).__name__, error), file=stderr)
        return 1
    return 0


def _measured_costs(args, pools, history, now):
    """The cost measurements of the logged turns and the chain funding of
    the stamped episodes, before meter coverage."""
    cache = turn_log_cache(expand(args.out))
    logs = turn_logs(expand(args.sessions), pools, now, cache_dir=cache)
    workers, worker_logs, worker_issues = funding.read_workers(
        expand(args.runs), lambda model: pools_of(model, pools),
        now - MEASURE_SPAN, now)
    body = admission_reservations.measure(
        history, logs, now, rate_logs=worker_logs)
    episodes, episode_issues = funding.read_episodes(
        expand(args.sessions), lambda model: pools_of(model, pools),
        now - MEASURE_SPAN, now, cache_dir=cache)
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
    turns = _funding_turns(args, episodes, body["funding"], now)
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
    return body


def _funding_turns(args, episodes, funding_body, now):
    """The turns that paid for dependent jobs, Main's among them when its
    transcripts are readable; an unreadable Main is uncertain funding."""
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
        # Main 469: read from where the last measure stopped, saved beside
        # the measurements, not the whole transcript at every refresh.
        main_reads = funding.read_main(
            expand(args.main_transcripts), now - MEASURE_SPAN, now,
            state=os.path.join(os.path.dirname(os.path.abspath(
                expand(args.out))), MAIN_OFFSETS))
        if main_reads["reads"] is not None:
            turns.append({
                "id": admission_chain.session_turn(
                    admission_chain.MAIN),
                "owner": admission_chain.MAIN,
                "reads": main_reads["reads"], "origins": [],
                "source": main_reads["source"]})
        else:
            funding_body.setdefault("uncertain", []).append(
                {"owner": admission_chain.MAIN,
                 "reason": main_reads["reason"]})
    return turns


def _coverage(args, pools, now):
    """Each pool's cited meter-coverage calibration, kept from the previous
    measurements or read from the calibration file."""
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
    return coverage


def _check(args, stdout, stderr, replay):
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
    mark_chained(pools, model_chain.chains_path(args.chains, os.environ),
                 stderr)
    now = _now(replay)
    every_pool = pools
    retired = retired_pools(every_pool, history, now)
    pools = [pool for pool in pools if pool["name"] not in retired]
    job = _check_job(args, pools, cls, now)
    queued += job.pop("queued_from_sessions")
    # The foremen in /proc count only through the reservations they hold
    # (set_slots); --running is counted as given.
    running = list(args.running)
    if args.running_from_proc:
        started, holders = {}, {}
        running_models(
            args.running_from_proc, {os.getpid(), *args.exclude_pid},
            started=started, holders=holders)
        job["started_jobs"] = started
        job["started_holders"] = holders
    status, selected, label, provider = _judged_pools(args, pools, now, stderr)
    if status is not None:
        return status
    key = args.reservation_id or str(uuid.uuid4())
    job["id"] = key
    owner = args.reservation_owner or args.coordinator or label
    try:
        path = expand(args.reservations)
        if path is None:
            raise ValueError("no reservation ledger path")
        with admission_reservations.transaction(path) as ledger:
            # A contended lock may span a reset. Explicit --now is a replay
            # input; live checks sample time after obtaining the lock, and
            # judge the windows that ended and began at that time.
            locked_now = _now(replay)
            live, view = judged_windows(every_pool, history, locked_now)
            names = {pool["name"] for pool in live}
            judged = [pool for pool in selected if pool["name"] in names]
            if selected and not judged:
                raise ValueError("every window of the job ended while "
                                 "waiting for the ledger")
            # A check outside the set (a session's turn, a deferred
            # record's run) counts the slots the set's reservations hold,
            # as the set's own decisions do
            # (formal/admission_waiting_set.tla:NoConcurrencyOverrun), once
            # the reservations of dead holders are failed (Fail). A
            # session's turn and an Agent subagent give no
            # --running-from-proc, so their holders are read in /proc.
            proc_root = args.running_from_proc or "/proc"
            ledger.release_dead(proc_root, lambda: started_keys(proc_root))
            # The foreman that asked, this process's parent, read in the
            # tree its holders are checked in, as a join's holder is.
            holder = (admission_reservations.process_holder(
                os.getppid(), proc_root) if args.hold_slot else None)
            set_slots(ledger, key, job, judged, own=holder)
            decision = reserved_decision(
                ledger, judged, view,
                job, running + job["admitted_running"], queued, locked_now,
                key, owner, provider, args.cost_bound_points,
                holder=holder, hold_slots=args.hold_slot)
    except (OSError, ValueError, KeyError, TypeError) as error:
        print("admission: reservation accounting gave no answer (%s: %s): "
              "refused" % (type(error).__name__, error), file=stderr)
        return NOT_CAPACITY
    record_decision(decision_row(
        locked_now, decision.admitted,
        None if decision.admitted else decision.reason, job, owner, judged,
        view))
    if not decision.admitted:
        print("admission: %s" % decision.reason, file=stderr)
        names = open_pools(live, view, locked_now)
        if names:
            print("admission: pools open to a worker's job now: %s"
                  % ", ".join(names), file=stderr)
        return 1
    for line in _admitted_lines(args):
        print(line, file=stdout)
    print("reservation: %s" % key, file=stdout)
    return 0


def _judge_dispatch(args, ledger, pools, history, job, running, now, key,
                    proc_root):
    """Set on the coordinator turn `job` its drainer, `turn_holder`
    (check's parent, read in `proc_root`), and `dispatch_pools`, the
    worker pools of `pools` it may pass its pace line for
    (idle_worker_pools, F1263).

    No answer is no exemption: a model whose marks cannot be read is taken
    as marked, and a turn whose drainer is gone is exempt for no pool and
    recorded as no open turn, since nothing could tell when its slot is
    free again (Ledger.release_dead). A drainer's stat that is malformed
    or cannot be read raises, as for a reservation's holder."""
    availability = model_chain.state_path(args.availability, os.environ)
    credit_ledger = expand(args.api_ledger)
    key_file = expand(api_route.KEY_FILE)

    def blocked(model):
        # F1264: a model whose route refuses every run, as foreman's
        # ApiRoute.refusal would, draws nothing; so does one whose ledger
        # or key file has no path, with HOME unset.
        route = api_route.model_of(model)
        if route is not None and (
                credit_ledger is None or key_file is None
                or api_route.refusal(route, credit_ledger, key_file)
                is not None):
            return True
        try:
            return mark_refusal(model, availability, False, now) is not None
        except model_chain.ChainError:
            return True

    job["turn_holder"] = admission_reservations.live_holder(
        os.getppid(), proc_root)
    job["dispatch_pools"] = [] if job["turn_holder"] is None else (
        idle_worker_pools(ledger, pools, history, job, running, now, key,
                          blocked))


def _check_job(args, pools, cls, now):
    """The job `check` judges, read from its flags; its key
    `queued_from_sessions` holds the other sessions' waiting turns."""
    job = {"priority": args.priority, "queued_at": args.queued_at,
           "deciding": args.deciding, "class": cls,
           "coordinator": args.coordinator}
    job["work_priority"] = args.work_priority
    job["dispatching_turn"] = args.dispatching_turn
    job["expires_at"] = args.work_expiry
    job["service_seconds"] = args.service_seconds
    job["work_claims"] = admission_policy.read_claims(args.work_claims)
    job["job_kind"] = args.job_kind or (
        TURN_KIND_PREFIX + args.turn if args.turn else DEFAULT_JOB_KIND)
    job["draws"] = _draws(args.model, pools)
    if args.cost_measurements:
        try:
            job["cost_measurements"] = read_json(
                args.cost_measurements, "cost measurements")
        except InputError as error:
            job["measurement_note"] = (
                "cost measurements unavailable: " + str(error))
    job["queued_from_sessions"] = []
    return job


def _blocked_launches(args, pools, job, now):
    """The deferred launches blocked by a mark that names its end, as
    planned demand (F971); none when the marks cannot be read."""
    try:
        marks = model_chain.Availability(
            model_chain.state_path(args.availability, os.environ))
    except model_chain.ChainError:
        return []
    return admission_policy.blocked_launches(
        deferred_launch.load(job["chain_inputs"]["deferred"]),
        lambda model: pools_of(model, pools),
        lambda entry, at, deciding: marks.blocking(
            mark_entry(entry), at, deciding=deciding),
        job.get("cost_measurements"), now, deferred_launch.launcher_class,
        claim_seconds=deferred_launch.CLAIM_SECONDS)


def _judged_pools(args, pools, now, stderr):
    """(status, pools, label, provider) of the job: the status is the exit
    of a refusal before any pool is judged, else None."""
    if args.model:
        status = _model_refusals(args, pools, now, stderr)
        if status is not None:
            return status, None, None, None
        return (None, *_model_job(args.model, pools))
    pool = next((p for p in pools if p.get("name") == args.pool), None)
    if pool is None:
        print("admission: no pool named %s, which is no answer: refused"
              % args.pool, file=stderr)
        return NOT_CAPACITY, None, None, None
    if API_PROVIDER in [name.lower()
                        for name in pool.get("providers", ())]:
        why = ledger_refusal(API_PROVIDER + "/", expand(args.api_ledger))
        if why:
            print("admission: %s" % why, file=stderr)
            return NOT_CAPACITY, None, None, None
    provider = ("/".join(pool.get("providers", ()))
                or pool.get("meter") or args.pool)
    return None, [pool], args.pool, provider


def _model_refusals(args, pools, now, stderr):
    """The exit of a refusal of the job's models before any pool is judged,
    else None. Every model's no-answer refusals are judged first, then
    every model's marks, and every reason is printed: a no-answer (an API
    refusal, an api/ model of no pool, marks that cannot be read) exits
    NOT_CAPACITY, which a mark on any model does not hide; else a mark
    exits 1."""
    no_answers, marks = [], []
    for model in args.model:
        refusal = ledger_refusal(model, expand(args.api_ledger))
        if not refusal and provider_of(model) == API_PROVIDER and not (
                pools_of(model, pools)):
            refusal = ("%s matches no pool, so nothing paces it: refused"
                       % model)
        if refusal:
            no_answers.append(refusal)
    availability = model_chain.state_path(args.availability, os.environ)
    for model in args.model:
        try:
            why = mark_refusal(model, availability, args.deciding, now)
        except model_chain.ChainError as error:
            no_answers.append("cannot read the marks (%s), which is no "
                              "answer: refused" % error)
            break
        if why:
            marks.append(why)
    for reason in no_answers + marks:
        print("admission: %s" % reason, file=stderr)
    if no_answers:
        return NOT_CAPACITY
    return 1 if marks else None


def _model_pools(models, pools):
    """The pools any of `models` draws, each once, in the order drawn."""
    drawn = {}
    for model in models:
        for pool in pools_of(model, pools):
            drawn.setdefault(pool["name"], pool)
    return list(drawn.values())


def _draws(models, pools):
    """How many of `models` draw each pool, by pool name
    (formal/admission_waiting_set.tla, CostOf: a job's cost on a pool is
    the sum of its models' bounds there)."""
    draws = {}
    for model in models or ():
        for pool in pools_of(model, pools):
            draws[pool["name"]] = draws.get(pool["name"], 0) + 1
    return draws


def _model_job(models, pools):
    """(pools, label, provider) of a job of `models`: the pools any of them
    draws (_model_pools), its default owner (_label) and its provider
    identity (_provider)."""
    return _model_pools(models, pools), _label(models), _provider(models)


def _label(models):
    """The default owner of a job of `models`: its models, sorted and
    comma-separated, so their order on the command line is not part of
    the work's identity (Ledger.existing_cost, check_identity)."""
    return ",".join(sorted(models))


def _provider(models):
    """The job's provider identity in the ledger: the sorted set of its
    models' providers, comma-separated. The ledger compares it whole
    (Ledger.existing_cost, check_identity) and copies it into its breach
    records; nothing parses it as one provider's name."""
    return ",".join(sorted({provider_of(model) for model in models}))


def _admitted_lines(args):
    """The `admitted:` line for each of the job's models, or its pool."""
    return ["admitted: " + name for name in (args.model or [args.pool])]


def _parse(argv):
    """admission.py's arguments; a model named more than once is one model
    of the job, as foreman.py:admission_refusal asks once per entry."""
    args = _parser().parse_args(argv)
    if getattr(args, "model", None):
        args.model = list(dict.fromkeys(args.model))
    return args


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
