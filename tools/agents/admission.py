# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Whether a job or a coordinator's turn may start now (F1276).

    admission.py check (--pool NAME | --model MODEL ...) --priority N
        [--turn cold|warm] [--job-kind KIND] [--running PROVIDER_OR_MODEL ...]
        [--running-from-proc ROOT [--exclude-pid PID ...]] [--hold-slot]
        [--pools FILE] [--history FILE] [--now WHEN] [--availability FILE]
        [--chains FILE] [--deciding] [--api-ledger FILE]
        [--coordinator NAME [--classes FILE]] [--work-priority N]
        [--work-claims JSON] [--reservations FILE] [--reservation-id ID]
        [--reservation-owner OWNER] [--join-set [--launch JSON]]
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

check prints an `admitted:` line per model (or the pool) and
`reservation: KEY`, and exits 0, when the job may start; it exits 1 with
the reason on stderr when a pool refuses it, and 3 (NOT_CAPACITY) when
there is no answer: an input that cannot be read, a poisoned --api-ledger
or an `api/MODEL` of no pool. Nothing running is ever stopped.

A job of several models (--model repeated) is one entry and one
reservation, judged on every pool any of its models draws. With --model,
a live model_chain mark on the model refuses the job (the provider's
`@non-deciding` mark unless --deciding).

Each pool is asked three things (admit): its concurrency, one screen at a
time on a pool no chain draws, and the one quota rule, quota_refusal: the
pool's latest meter reading against its line, plus a bounded allowance
for a coordinator's turn and a deciding review (waited_on;
docs/rules/process/pace-claude-quota.md). Nothing is priced or reserved in
points and no job is exempt.

--join-set makes the job an entry of the waiting set, which decide walks
by rank and arrival, reserving each entry that fits; a reservation holds
its pools' slots until it completes, fails or its holder dies
(admission_reservations.py). cancel ID removes the waiting entry ID, or
its open reservation when no process or the caller (its parent process)
holds it, and exits 0; it exits 1 when there is neither, 4 (HELD) when
another process holds the reservation, and 5 (SERVED) when a decision
reserved the entry and the reservation has gone since. reservation-hold
makes the caller the holder of the open reservation ID; it exits 1 when ID
is completed or gone.

Every decision of check and of the waiting set is one line of the
decisions log (record_decision). See README.md, "admission".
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
import admission_policy  # noqa: E402
import admission_reservations  # noqa: E402
import api_credit  # noqa: E402
import api_route  # noqa: E402
import followups  # noqa: E402
import model_chain  # noqa: E402
import pick_cost  # noqa: E402
import priority_class  # noqa: E402

DEFAULT_POOLS = "~/.config/dcfs/pools.toml"
DEFAULT_CLASSES = priority_class.DEFAULT_CLASSES
class_of = priority_class.class_of
DEFAULT_HISTORY = "~/.cache/dcfs-dashboard/pools_history.json"
DEFAULT_RESERVATIONS = "~/.cache/dcfs/" + admission_reservations.FILE_NAME
# One line per decision of check and of the waiting set (record_decision).
DEFAULT_DECISIONS = "~/.cache/dcfs/admission_decisions.jsonl"
# The checkout whose tools run, which finds main for outage_rows.
TOOLS = os.path.dirname(os.path.abspath(__file__))
TURN_KIND_PREFIX = admission_reservations.TURN_KIND_PREFIX
# The job_kind of a job that names none and is not a turn.
DEFAULT_JOB_KIND = "job"
# The names the claude backend takes besides claude-* ids (model_chain.py,
# CLAUDE_MODEL_ALIASES).
CLAUDE_ALIASES = model_chain.CLAUDE_MODEL_ALIASES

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


# The Claude login a job runs under when its environment names none: the
# CLI's own default configuration directory.
DEFAULT_ACCOUNT = model_chain.DEFAULT_LOGIN


def account_path(path):
    """A login's configuration directory as one comparable path."""
    full = expand(path)
    return os.path.normpath(full) if full else path


def account_pools(pools, account):
    """`pools` without those of another Claude login than `account` (a
    configuration directory; None is DEFAULT_ACCOUNT). A pool that names
    a `config_dir` is that login's alone: russ's two subscriptions are two
    weeks with two meters, and a job spends the one its CLAUDE_CONFIG_DIR
    logs it in to (russ, 2026-12-01, of spending from his second account:
    "Yes, proceed as planned."). A pool that names none is every
    login's."""
    mine = account_path(account or DEFAULT_ACCOUNT)
    return [pool for pool in pools if "config_dir" not in pool
            or account_path(pool["config_dir"]) == mine]


def with_account(argv, environ):
    """The arguments `argv` of a check, naming the login `environ` runs
    it under (--account) unless they name one or `environ` names none.
    The waiting set stores a job's arguments and another process, perhaps
    under another login, judges them later: the login is the job's, so it
    is in the arguments."""
    named = environ.get("CLAUDE_CONFIG_DIR")
    if (not named or argv[:1] != ["check"] or any(
            arg == "--account" or arg.startswith("--account=")
            for arg in argv)):
        return list(argv)
    return list(argv) + ["--account", os.path.normpath(named)]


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


def _timed_readings(history, pool):
    """(when, reading) of each reading of `pool`, oldest first.

    Raises ValueError unless each element of `history` is an object and
    each of `pool` has a readable `when`, a `used_pct` that is points
    (admission_reservations.points) and a `resets` that is absent, null or
    a readable time, so no reader of a reading's fields raises anything
    else. A history that is a walk's (WalkHistory) is parsed once for each
    pool, whatever the number of entries judged on it.
    """
    parsed = getattr(history, "parsed", None)
    if parsed is not None and pool in parsed:
        return list(parsed[pool])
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
    rows.sort(key=lambda pair: pair[0])
    if parsed is not None:
        parsed[pool] = rows
    return list(rows)


class WalkHistory(list):
    """The readings one walk of the waiting set judges every entry on.

    `parsed` holds each pool's _timed_readings, so a walk parses a pool's
    readings once, not once for each entry (F1305). The list is not
    changed once it is made: `parsed` would no longer be its readings.
    A history that is a plain list is parsed at every call.
    """

    def __init__(self, rows):
        super().__init__(rows)
        self.parsed = {}


def pool_readings(history, pool):
    """The readings of `pool`, oldest first (_timed_readings)."""
    return [row for _, row in _timed_readings(history, pool)]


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

    A file that cannot be read sets none, so every pool is held to one
    screen at a time: no answer about the chains is no exemption.
    """
    try:
        drawn = chain_models(model_chain.load_chains(chains_path), pools)
    except model_chain.ChainError as error:
        print("admission: cannot read the chain file (%s); every pool is "
              "held to one screen at a time" % error, file=stderr)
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


# The one quota rule (russ, 2026-11-29).
#
#
# russ, 2026-11-29: "I want you to redesign our quota spend regime. Look to
# achieve the goals with the simplest approach possible."; of the design
# below: "For the quota redesign details and the visibility change, I approve
# it."
#
# A weekly or monthly pool has a line: LINE_END percent by the
# share of the window gone. A job is admitted while the pool's latest reading
# is at or under the line plus the job's allowance: none for a worker,
# coordinator_allowance points for a coordinator's turn, so that coordinators
# can still dispatch to other pools when their own pool is a little over (or
# russ's own use has pushed it over), and for a deciding review (waited_on).
# Any other pool (session, daily, credit) is not paced: it admits until its
# reading says it is used up.
#
# The rule reads the meter and nothing else. It estimates no job's cost,
# reserves no quota and knows no exemption (an outage and a dispatching turn
# are judged like any job; a deciding review has only the bounded
# allowance). What runs when the line is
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
# meter, and a paced pool with a broken meter refuses its own jobs until
# that reading's window ends; from then the pool has no reading of its
# current window and admits (line_reading).
LINE_STALE = datetime.timedelta(days=1)
# The sweep's idle tells read a pool's reading by the same age
# (deferred_launch.bucket_state).
STALE = LINE_STALE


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


def line_reading(history, pool, now):
    """The reading that judges `pool` at `now`, or None.

    It is the last of the pool's readings in `history` taken at or before
    `now`, the later in the history of two taken at one time, unless its
    window has ended: an ended window's reading says nothing of the window
    that follows it, which begins at zero. Raises ValueError for readings
    that cannot be read (_timed_readings).
    """
    for when, row in reversed(_timed_readings(history, pool)):
        if when <= now:
            if (row.get("resets") is not None
                    and parse_time(row["resets"]) <= now):
                return None
            return row
    return None


def line_at(pool, resets, now):
    """The percent `pool`'s line stands at `now`, its window ending at
    `resets`."""
    hours = line_hours(pool)
    left = (parse_time(resets) - now).total_seconds() / 3600.0
    paced = hours - _line_early(pool)
    return LINE_END * min(max((hours - left) / paced, 0.0), 1.0)


def line_early(pool):
    """The hours before its reset that `pool`'s line ends (its
    `line_early_hours` in pools.toml; 0 when it names none): the line
    reaches LINE_END that much before the window ends, so that a pool is
    spent before its reset although the pacing is inexact (russ,
    2026-12-01: "runs all quota pools out except max2 12h before its
    expiration. That way there's some room for inaccuracy in our
    pacing."). Raises ValueError for one that is no number of hours from
    0 to under the pool's window."""
    early = pool.get("line_early_hours", 0.0)
    if (isinstance(early, bool) or not isinstance(early, (int, float))
            or not 0 <= early < line_hours(pool)):
        raise ValueError("a line_early_hours that is no number of hours "
                         "from 0 to under its window")
    return float(early)


def _line_early(pool):
    """line_early, or 0 for one that cannot be: quota_refusal refuses the
    pool for it before any line is drawn."""
    try:
        return line_early(pool)
    except ValueError:
        return 0.0


def line_offset(pool):
    """The points `pool`'s `line_offset` in pools.toml moves its line by,
    for every job: the one number russ changes by hand to open a pool
    further or hold it back (0 when the pool names none). Raises
    ValueError for one that is no number."""
    offset = pool.get("line_offset", 0.0)
    if isinstance(offset, bool) or not isinstance(offset, (int, float)):
        raise ValueError("a line_offset that is no number")
    return float(offset)


def line_opens_at(pool, resets, used, allowance):
    """When `pool`'s line plus `allowance` reaches `used`, or None when it
    does not before the reset."""
    need = (used - allowance) / LINE_END
    if need > 1.0:
        return None
    hours = line_hours(pool)
    paced = hours - _line_early(pool)
    return parse_time(resets) - datetime.timedelta(
        hours=hours - paced * max(need, 0.0))


def quota_refusal(pool, reading, coordinator, now):
    """Why `pool` does not admit a job now, or None.

    `reading` is the pool's line_reading at `now` (with `when`,
    `used_pct` and `resets`), or None: a pool with no reading of its
    current window has used none of it. `coordinator` says the job has
    the allowance, and may name what it is (waited_on) for the refusal's
    text.
    """
    name = pool["name"]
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
    try:
        offset = line_offset(pool)
        line_early(pool)
    except ValueError as error:
        return "%s has %s: refused (this pool only)" % (name, error)
    allowance = coordinator_allowance(now) if coordinator else 0.0
    at = line_at(pool, reading["resets"], now)
    limit = min(at + offset + allowance, LINE_END)
    if used <= limit:
        return None
    opens = line_opens_at(pool, reading["resets"], used,
                          offset + allowance)
    plus = " plus %g by its line_offset" % offset if offset else ""
    if coordinator:
        plus += " plus %g for %s" % (
            allowance, coordinator if isinstance(coordinator, str)
            else "a coordinator's turn")
    return ("%s is at %.1f%%, over its line of %.1f%%%s: refused; it "
            "opens %s" % (
                name, used, at, plus,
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
            reading = line_reading(history, pool["name"], now)
        except ValueError:
            reading = None
        if reading is not None:
            row["used_pct"] = reading["used_pct"]
            if line_hours(pool) is not None and reading.get("resets"):
                at = line_at(pool, reading["resets"], now)
                allowance = (coordinator_allowance(now)
                             if waited_on(job) else 0.0)
                row["line"] = at
                try:
                    allowance += line_offset(pool)
                except ValueError:
                    pass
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


def admit(pool, history, job, running, now):
    """Whether `job` may start in `pool` now: a Decision.

    The physical checks (the pool's concurrency, one screen at a time on a
    pool no chain draws) and then the one quota rule, quota_refusal:
    the pool's reading against its line, plus the allowance of a job other
    work waits on (waited_on). Nothing else withholds a job, and no job is
    exempt.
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
        reading = line_reading(history, pool["name"], now)
    except ValueError as error:
        return "%s: %s, which is no answer: refused (this pool only)" % (
            pool["name"], error)
    return quota_refusal(pool, reading, waited_on(job), now)


def _draws(pool):
    """The providers and routes whose jobs draw `pool`, in lower case."""
    return {name.lower() for name in
            (*pool.get("providers", ()), *pool.get("routes", ()))}


def marked_out(pool, marks, now):
    """Whether live marks cover every provider and route of `pool`.

    `marks` is a model_chain.Availability. The pool's `mark`, the key its
    own refusals are marked under, counts with them, and the job asked
    for is no deciding review, so a provider's non-deciding mark covers
    it. A pool that names none of them is covered by no mark.
    """
    keys = [mark_entry(name) for name in sorted(_draws(pool))]
    if pool.get("mark"):
        keys.append(pool["mark"])
    return bool(keys) and all(
        marks.blocking(key, now, deciding=False) for key in keys)


def open_pools(pools, history, now, marks, running, slots):
    """The pools a worker's job could start on now, for a refusal to name.

    A pool admits when it passes the quota rule, has a slot free (`running`
    and `slots` as admit counts them, `slots` by pool name) and is not
    marked_out. A job on a provider draws every pool of it, so a pool is
    named only when every pool that shares a provider or route with it
    admits too.
    """
    admitting = [
        pool for pool in pools
        if not marked_out(pool, marks, now)
        and concurrency_refusal(
            pool, running, slots.get(pool["name"], 0)) is None
        and line_refusal(pool, history, {}, now) is None]
    return [pool for pool in admitting
            if all(other in admitting for other in pools
                   if _draws(other) & _draws(pool))]


def open_lines(pools, history, now, availability, running, slots,
               account):
    """What a refusal says of the pools open to a worker's job now.

    The marks are those of the Claude login `account` (None is
    DEFAULT_ACCOUNT), the login the pools were narrowed to.

    Lines for admission to print: the open_pools by name; those of them
    that no meter reads (a zero-length window, zero_windows), which have
    no line and stay open until a refusal marks their provider; or, when
    the marks file `availability` cannot be read, that and no pool.
    """
    try:
        marks = model_chain.Availability(availability, account)
    except model_chain.ChainError as error:
        return ["cannot read the marks (%s), so the pools open now are not "
                "named" % error]
    listed = open_pools(pools, history, now, marks, running, slots)
    if not listed:
        return []
    lines = ["pools open to a worker's job now: %s"
             % ", ".join(pool["name"] for pool in listed)]
    unread = [pool["name"] for pool in listed
              if pool.get("window_seconds") == 0]
    if unread:
        lines.append("open only because no meter reads it, until a refusal "
                     "marks it: %s" % ", ".join(unread))
    return lines


def refusal_advice(args, ledger, key, job, pools, history, running, now,
                   holder):
    """The lines a refused check adds on the pools open now (open_lines).

    The slots are those `ledger` holds on every pool of the job's login,
    counted as the decision counted its own (set_slots, on a copy of
    `job`). The lines are advice and the refusal stands without them:
    when a pool cannot be judged, such as one whose config_dir is no
    path, the one line returned says that the open pools could not be
    named, with the error's type and text and no pool's name, and
    nothing is raised.
    """
    try:
        mine = account_pools(pools, args.account)
        others = dict(job)
        set_slots(ledger, key, others, mine, own=holder)
        return open_lines(
            mine, history, now,
            model_chain.state_path(args.availability, os.environ),
            running + others["admitted_running"], others["reserved_slots"],
            args.account)
    except Exception as error:
        # An isolation point: whatever the advice cannot do, the decision
        # it follows is made and is not undone or replaced by it.
        return ["the pools open now could not be named (%s: %s)"
                % (type(error).__name__, error)]


def pick_view(model, pools, history, ledger_body, measurements, running, now,
              job_kind=DEFAULT_JOB_KIND, api_refusal=api_route.refusal):
    """What the model chain's pick weighs of admission for `model` now,
    changing nothing: {"refused", "window_end", "service"}.

    `refused` is why a job of `job_kind` would be refused on one of the
    model's pools (pools_of) now: its concurrency or the quota rule
    (line_refusal); or, for an entry of the API route, why the route would
    refuse the launch (`api_refusal`, api_route.refusal: foreman asks the
    same before it starts the run). `window_end` is the earliest reset of
    those pools' current readings (line_reading), None when no reading
    names one, and
    pick_cost.ENDS_NOW when a pool has a zero window. `service` is None:
    nothing measures a job's service. `ledger_body` and `measurements` are
    not read.
    """
    refused, ends, zero = None, [], False
    api_model = api_route.model_of(model)
    if api_model:
        refused = api_refusal(api_model)
    mine = account_pools(pools, os.environ.get("CLAUDE_CONFIG_DIR"))
    for pool in pools_of(model, mine):
        refused = (refused or concurrency_refusal(pool, running)
                   or line_refusal(pool, history, {"job_kind": job_kind},
                                   now))
        if pool.get("window_seconds") == 0:
            zero = True
            continue
        reading = line_reading(history, pool["name"], now)
        if reading is not None and reading.get("resets") is not None:
            ends.append(reading["resets"])
    end = None
    if zero:
        end = pick_cost.ENDS_NOW
    elif ends:
        # One form, so that the pick may order the ends as text.
        end = min(map(parse_time, ends)).strftime("%Y-%m-%dT%H:%M:%SZ")
    return {"refused": refused, "window_end": end, "service": None}


def mark_refusal(model, availability, deciding, now, account=None):
    """Why a model_chain mark refuses `model`, or None.

    The marks are those of the Claude login `account` (a configuration
    directory; None is DEFAULT_ACCOUNT). An unreadable marks file raises
    model_chain.ChainError; a file that does not exist is no marks.
    """
    blocked = model_chain.Availability(availability, account).blocking(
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
    zero-length window: no line, only the physical checks (Main 485,
    F979)."""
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
    whole (model_chain.merge_config), so a local file that does not mention
    the ramp keeps it; a local ramp key overrides the seed's, and
    ramp_hours = 0 turns it off. Admission reads no ramp: the sweep's idle
    tells do (deferred_launch.py)."""
    ramps = {pool.get("name"): {key: pool[key] for key in RAMP_KEYS
                                if key in pool} for pool in seeded}
    return [pool if any(key in pool for key in RAMP_KEYS)
            else dict(ramps.get(pool.get("name"), {}), **pool)
            for pool in pools]


def read_history(path):
    """The readings of pools_history.json.

    An empty list when the file does not exist yet, so no pool has a
    reading. A history that is not a list of objects is an InputError.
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
    read: a wrong table would otherwise give every coordinator the rank of
    class 1 or none of it."""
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


def reserved_decision(ledger, pools, history, job, running, now, key, owner,
                      provider, holder=None, hold_slots=False):
    """Judge the job on every pool (admit) and reserve its slots, in the
    caller's one transaction. Nothing is charged: a reservation holds only
    slots. `hold_slots` is Ledger.reserve's: the key holds its pools' slots.
    """
    ledger.reconcile(now)
    ledger.check_identity(key, owner, provider, {})
    for pool in pools:
        decision = admit(pool, history, job, running, now)
        if not decision.admitted:
            return decision
    ledger.reserve(key, owner, provider, {}, now,
                   slot_pools=[pool["name"] for pool in pools], holder=holder,
                   hold_slots=hold_slots)
    return Decision(True, "admitted")


def _judge_waiting(judge, key, entry, now):
    """Keep an unreadable job's no-answer local to that entry (F1100)."""
    try:
        return judge(key, entry, now)
    # _waiting_context rejects stored argv with ValueError; its
    # read_pools/read_history/read_classes raise InputError for bad files,
    # and running_models raises OSError when it cannot list proc_root.
    except (ValueError, OSError, InputError) as error:
        return {"job": {},
                "error": "%s: %s" % (type(error).__name__, error)}


# The outcomes of _judge_entry.
FITS = "fits"
WAITS = "waits"
NO_ANSWER = "no answer"
# An entry's outcome and the reason it does not fit (None if it fits).
Judgement = collections.namedtuple("Judgement", "outcome reason")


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

    Each entry is judged with _judge_entry; no entry waits behind another.
    `judge(key, entry, now)` supplies a dict of job, pools, history,
    running, owner and provider (the reserved_decision inputs), optionally
    mark (a model mark's reason) or refusal (any other refusal before the
    pools are judged, which is no answer). The judge must not reserve.
    Whether an entry has an answer (_no_answer) is judged once, before the
    walk, and an entry without one walks last, after every entry with one,
    whatever its rank. If `walked` is given, decide appends every waiting
    id to it in walk order. With `joined_key`, a join's key, only that
    entry keeps `holder`; the others the walk reserves are left unclaimed
    (Ledger.unclaim), for the next decide's caller to claim and start
    (F1202). A turn's reservation is left unclaimed too, but for a join
    of the turn itself: its drainer starts it (F1100). Until then they
    hold their slots, which no holder check releases.

    Returns (reserved ids, ordered mapping of waiting ids to reasons).
    """
    ledger.release_dead(proc_root, lambda: started_keys(proc_root))
    work = []
    for key, entry in ledger.waiting().items():
        context = _judge_waiting(judge, key, entry, now)
        detail = _no_answer(ledger, key, context, now, holder)
        # No answer cannot be admitted, so it walks after all answered
        # work, of any rank.
        last = detail is not None
        rank = (0 if last
                else admission_policy.inherited(context["job"], now)[0])
        work.append(((last, rank, entry["arrival"]), key, entry, context,
                     detail))
    work.sort(key=lambda item: item[0])
    if walked is not None:
        walked.extend(item[1] for item in work)
    reserved, reasons = [], {}
    for _, key, entry, context, detail in work:
        judgement = _judge_entry(ledger, key, context, now, holder, detail)
        if judgement.outcome == FITS or key == joined_key:
            # A waiting entry is logged when it joins and when it is
            # served, not at every walk that leaves it waiting.
            record_decision(decision_row(
                now, judgement.outcome == FITS, judgement.reason,
                context.get("job", {}), context.get("owner"),
                context.get("pools", ()), context.get("history", ())))
        if judgement.outcome == FITS:
            # Ledger.reserve owns removal from the waiting set, atomically
            # with the slot reservation.
            reserved.append(key)
            continue
        reasons[key] = judgement.reason
    for key in reserved:
        # A turn's reservation is unclaimed: its drainer starts it.
        entry = ledger.body["reservations"][key]
        if key != joined_key and (
                joined_key is not None
                or admission_reservations.is_turn(entry)):
            ledger.unclaim(key)
    return reserved, reasons


def _judge_entry(ledger, key, context, now, holder, detail):
    """Judge one waiting entry: it fits, waits, or has no answer.

    The one judgement of an entry, at a join, in decide's walk and in
    waiting's. An entry with no answer (`detail`, its _no_answer in
    `ledger` before the walk) is never admitted. A marked entry waits. Any
    other entry fits, reserving in `ledger`, or waits (_capacity_decision).
    """
    if detail is not None:
        return Judgement(NO_ANSWER, "no answer: " + detail)
    if context.get("mark"):
        return Judgement(WAITS, context["mark"])
    decision = _capacity_decision(ledger, key, context, now, holder=holder)
    if decision.admitted:
        return Judgement(FITS, None)
    return Judgement(WAITS, decision.reason)


def _probe(ledger):
    """A copy of `ledger` for a judgement that must change nothing.

    It has no breach record: no judgement reads one, they are most of a
    ledger's size, and a walk makes one probe for each entry.
    """
    body = {field: value for field, value in ledger.body.items()
            if field != "breaches"}
    body = copy.deepcopy(body)
    body["breaches"] = {}
    return admission_reservations.Ledger(body)


def _no_answer(ledger, key, context, now, holder=None):
    """Why an entry has no answer about capacity, or None.

    A context the judge could not build or a refusal before the pools
    (_judged_pools) has none. Otherwise every pool is asked, past a model
    mark and past a pool that has no answer (_pool_answers), and then the
    capacity predicate must answer on a copy of the ledger. An id still
    reserved cannot join. Changes nothing.
    """
    if "error" in context:
        return context["error"]
    if context.get("refusal"):
        return context["refusal"]
    probe = _probe(ledger)
    problems = []
    if key in ledger.body["reservations"]:
        problems.append("ValueError: waiting id already reserved")
    for pool in context["pools"]:
        try:
            _pool_answers(context, pool)
        except ValueError as error:
            problems.append("ValueError: %s" % error)
    if not problems:
        try:
            _capacity_decision(probe, key, context, now, holder=holder)
        # Ledger.check_identity rejects conflicting stored work.
        except ValueError as error:
            problems.append("ValueError: %s" % error)
    return "; ".join(problems) or None


def _pool_answers(context, pool):
    """Raise ValueError unless `pool` can answer for the entry: its
    concurrency limit, where it has one, is a count
    (concurrency_is_count), and its readings can be read."""
    limit = pool.get("concurrency")
    if limit is not None and not concurrency_is_count(limit):
        raise ValueError("invalid concurrency limit for " + pool["name"])
    pool_readings(context["history"], pool["name"])


def set_slots(ledger, key, job, pools, own=None):
    """Record on `job` the slots the set's open reservations hold.

    It writes job["reserved_slots"] and job["screen_slots"], each a count
    by pool name, of the reservations of `ledger` on `pools`, the pool
    dicts judged. Every open reservation but `key`'s, and but those whose
    holder is `own` (the asking foreman's identity, pid and start time:
    its own keys, of its other models), holds a slot on its slot pools,
    counted once with the job it started: the foreman that carries its
    --reservation-id (job["started_jobs"]), or the one that is its holder,
    a join admitted at once or a check's run with --hold-slot (job["started_holders"]).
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


def _capacity_decision(ledger, key, context, now, holder=None):
    """Run the reservation predicate on the entry's pools.

    With the slots the set's other reservations hold (set_slots)."""
    ledger.reconcile(now)
    job = dict(context["job"])
    set_slots(ledger, key, job, context["pools"])
    return reserved_decision(
        ledger, context["pools"], context["history"], job,
        list(context["running"]) + job["admitted_running"], now, key,
        context["owner"], context["provider"], holder=holder)


def _runs_on_provider(pool, run):
    """Whether StartedJob `run` has a model of one of `pool`'s providers."""
    providers = {name.lower() for name in pool.get("providers", ())}
    return any(provider_of(entry) in providers for entry in run.entries)


def _waiting_context(key, entry, now, stderr, proc_root=None, exclude_pids=(),
                     seen=None):
    """Re-read a stored check at event time, not at its original --now.

    `seen`, a dict one walk passes for each of its entries, keeps what
    the entries share: the history of a path, and the foremen a process
    root shows. Both are read once for the walk, not once for each entry.
    """
    seen = {} if seen is None else seen
    try:
        args = _parse(entry["argv"])
    except SystemExit as error:
        raise ValueError("invalid stored check arguments") from error
    pools = read_pools(args.pools)
    mark_chained(pools, model_chain.chains_path(args.chains, os.environ),
                 stderr)
    if ("history", args.history) not in seen:
        seen["history", args.history] = WalkHistory(
            read_history(args.history))
    history = seen["history", args.history]
    cls = (class_of(args.coordinator, read_classes(args.classes))
           if args.coordinator else None)
    job = _check_job(args, cls)
    job["id"] = key
    running = _stored_running(args, job, proc_root, exclude_pids, seen)
    # A mark still leaves the entry in the set with its place and pools.
    # _judged_pools owns the mark and API-ledger checks and their
    # diagnostics.
    diagnostics = io.StringIO()
    status, selected, label, provider = _judged_pools(
        args, pools, now, diagnostics)
    if selected is None:
        selected, label, provider = (
            _model_job(args.model, account_pools(pools, args.account))
            if args.model else
            ([pool for pool in pools if pool["name"] == args.pool],
             args.pool, provider_of(args.pool)))
    return {"job": job, "pools": selected, "history": history,
            "running": running,
            "owner": args.reservation_owner or args.coordinator or label,
            "provider": provider,
            "mark" if status == 1 else "refusal": (
                _refusal_detail(diagnostics.getvalue())
                if status is not None else None)}


def _stored_running(args, job, proc_root, exclude_pids, seen):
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
        listing = ("foremen", proc_root, frozenset(exclude))
        if listing not in seen:
            started, holders = {}, {}
            running_models(proc_root, exclude, started=started,
                           holders=holders)
            seen[listing] = started, holders
        started, holders = seen[listing]
        job["started_jobs"] = dict(started)
        job["started_holders"] = dict(holders)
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

        seen = {}

        def judge(key, entry, now):
            return _waiting_context(
                key, entry, now, stderr, args.running_from_proc, seen=seen)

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
        ledger.reconcile(now)
    probe = _probe(ledger)
    judgement = _judge_entry(
        probe, key, context, now, holder,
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

    seen = {}

    def judge(entry_id, entry, at):
        return _waiting_context(entry_id, entry, at, stderr,
                                exclude_pids=args.exclude_pid, seen=seen)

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
    argv = with_account(argv, os.environ)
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
    return parser


def _check_flags(check):
    which = check.add_mutually_exclusive_group(required=True)
    which.add_argument("--pool", help="the pool to judge the job by")
    which.add_argument("--model", action="append",
                       help="the job's model; its provider's pools judge "
                       "it; repeatable: a job of several models is one "
                       "entry")
    check.add_argument("--priority", type=int, required=True,
                       help="the job's rank in the waiting set, unless a "
                       "class, --work-priority or a work claim gives one")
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
    check.add_argument("--pools", default=os.environ.get(
        "DCFS_POOLS", DEFAULT_POOLS))
    check.add_argument("--history", default=DEFAULT_HISTORY)
    check.add_argument("--now", default=None)
    check.add_argument("--availability", default=None,
                       help="the model_chain marks file (default: as "
                       "model_chain.py)")
    check.add_argument("--chains", default=None,
                       help="the chain file whose entries' pools are not "
                       "held to one screen at a time; unreadable, every "
                       "pool is (default: as model_chain.py)")
    check.add_argument("--turn", choices=("cold", "warm"), default=None,
                       help="the job is a coordinator's turn: the default "
                       "--job-kind")
    check.add_argument("--account", default=None,
                       help="the Claude login the job runs under, a "
                       "configuration directory (default: the "
                       "environment's CLAUDE_CONFIG_DIR, else ~/.claude): "
                       "a pool that names a config_dir judges only its "
                       "own login's jobs")
    check.add_argument("--deciding", action="store_true",
                       help="the job is a deciding review: it has a "
                       "turn's allowance over its pool's line, and a "
                       "provider's @non-deciding mark does not refuse it")
    check.add_argument("--coordinator", default=None, metavar="NAME",
                       help="the default owner, and the waiting set's rank "
                       "from the coordinator's class")
    check.add_argument("--classes", default=DEFAULT_CLASSES)
    check.add_argument("--api-ledger", default=api_credit.LEDGER,
                       help="the Anthropic API credit ledger whose poison "
                        "marker bars api/ jobs")
    check.add_argument("--job-kind", default=None,
                       help="defaults to %s, or %scold or %swarm with "
                       "--turn; a kind that starts with %s is a turn"
                       % (DEFAULT_JOB_KIND, TURN_KIND_PREFIX,
                          TURN_KIND_PREFIX, TURN_KIND_PREFIX))
    check.add_argument("--reservation-id", default=None,
                       help="stable id for idempotent retries of the same work")
    check.add_argument("--reservation-owner", default=None)
    check.add_argument("--work-priority", type=int, default=None,
                       help="the waiting set's rank")
    check.add_argument("--work-claims", default="[]",
                       help="JSON claims whose priority may raise the rank")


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
    """Fail as an event (F1226): release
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


def _check(args, stdout, stderr, replay):
    try:
        pools = read_pools(args.pools)
        history = read_history(args.history)
        cls = (class_of(args.coordinator, read_classes(args.classes))
               if args.coordinator else None)
    except (OSError, ValueError, InputError) as error:
        print("admission: cannot read the %s, which is no answer: refused"
              % (error.args[0] if isinstance(error, InputError)
                 else "pools"), file=stderr)
        return NOT_CAPACITY
    mark_chained(pools, model_chain.chains_path(args.chains, os.environ),
                 stderr)
    now = _now(replay)
    job = _check_job(args, cls)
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
    status, judged, label, provider = _judged_pools(args, pools, now, stderr)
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
            # input; live checks sample time after obtaining the lock.
            locked_now = _now(replay)
            # A check outside the set (a session's turn, a deferred
            # record's run) counts the slots the set's reservations hold,
            # as the set's own decisions do, once the reservations of dead
            # holders are failed. A session's turn and an Agent subagent
            # give no --running-from-proc, so their holders are read in
            # /proc.
            proc_root = args.running_from_proc or "/proc"
            ledger.release_dead(proc_root, lambda: started_keys(proc_root))
            # The foreman that asked, this process's parent, read in the
            # tree its holders are checked in, as a join's holder is.
            holder = (admission_reservations.process_holder(
                os.getppid(), proc_root) if args.hold_slot else None)
            set_slots(ledger, key, job, judged, own=holder)
            decision = reserved_decision(
                ledger, judged, history, job,
                running + job["admitted_running"], locked_now, key, owner,
                provider, holder=holder, hold_slots=args.hold_slot)
            # Under the same lock as the decision, whose slots it counts.
            advice = []
            if not decision.admitted:
                advice = refusal_advice(
                    args, ledger, key, job, pools, history, running,
                    locked_now, holder)
    except (OSError, ValueError, KeyError, TypeError) as error:
        print("admission: reservation accounting gave no answer (%s: %s): "
              "refused" % (type(error).__name__, error), file=stderr)
        return NOT_CAPACITY
    record_decision(decision_row(
        locked_now, decision.admitted,
        None if decision.admitted else decision.reason, job, owner, judged,
        history))
    if not decision.admitted:
        print("admission: %s" % decision.reason, file=stderr)
        for line in advice:
            print("admission: %s" % line, file=stderr)
        return 1
    for line in _admitted_lines(args):
        print(line, file=stdout)
    print("reservation: %s" % key, file=stdout)
    return 0


def _check_job(args, cls):
    """The job `check` judges, read from its flags: what ranks it in the
    waiting set (admission_policy.inherited), and whether it is a turn
    or a deciding review (waited_on)."""
    return {"priority": args.priority, "class": cls,
            "deciding": args.deciding,
            "work_priority": args.work_priority,
            "work_claims": admission_policy.read_claims(args.work_claims),
            "job_kind": args.job_kind or (
                TURN_KIND_PREFIX + args.turn if args.turn
                else DEFAULT_JOB_KIND)}


def _judged_pools(args, pools, now, stderr):
    """(status, pools, label, provider) of the job: the status is the exit
    of a refusal before any pool is judged, else None."""
    if args.model:
        status = _model_refusals(args, pools, now, stderr)
        if status is not None:
            return status, None, None, None
        return (None, *_model_job(
            args.model, account_pools(pools, args.account)))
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
        if not refusal and pools_of(model, pools) and not pools_of(
                model, account_pools(pools, args.account)):
            refusal = ("%s has no pool of the login %s, so nothing paces "
                       "it: refused" % (model, account_path(
                           args.account or DEFAULT_ACCOUNT)))
        if refusal:
            no_answers.append(refusal)
    availability = model_chain.state_path(args.availability, os.environ)
    for model in args.model:
        try:
            why = mark_refusal(model, availability, args.deciding, now,
                               args.account)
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
