#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Mission Control, the second dashboard (plan step 25.94).

Two views of the project, Ops (are the pools on track, what is waiting on russ,
which lanes, foremen and servers are busy, what the paid credit has spent) and
Product (what is being worked on, what is next, what landed this week, how far
each milestone is), collected into one state file, printed as text and written
as one static page:

    dashboard.py refresh [--read-meters]   collect, write state.json, index.html
    dashboard.py show                      print both views from state.json

State lives in $DCFS_DASHBOARD_DIR (default ~/.cache/dcfs-dashboard):
state.json, index.html, pools_history.json and credit_history.json, beside the
files dashboard_lanes.py keeps. The pools are configured in
~/.config/dcfs/pools.toml (or $DCFS_POOLS); see testdata/pools.example.toml.
Nothing here polls, retries or leaves a process running: `refresh` reads what is
on disk and asks a few commands once, and only `--read-meters` waits (in the
foreground, with the deadlines dashboard_lanes.py uses) for the two usage
meters. The page has no timer and no refresh tag; its one script only works
out the reading ages once, on load. See README.md in this directory.
"""

import argparse
import contextlib
import copy
import dataclasses
import datetime
import html
import io
import json
import os
import re
import shutil
import string
import subprocess
import sys
import tomllib

# python3 -I does not put the script's directory on sys.path.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cost_data  # noqa: E402
import dashboard_base as base  # noqa: E402
import dashboard_lanes as lanes  # noqa: E402
import followups  # noqa: E402
import model_chain  # noqa: E402
import opencode_go  # noqa: E402
import openrouter_meter  # noqa: E402
import pick_cost  # noqa: E402
import pool_price  # noqa: E402
import quota_share  # noqa: E402

UTC = datetime.timezone.utc
DAY = datetime.timedelta(days=1)

QUESTION_COLUMNS = ["id", "date", "kind", "text", "provisional", "status"]
QUESTION_KINDS = {"question", "approval", "review", "denial"}

POOL_KINDS = {"weekly", "monthly", "session", "daily", "credit"}
USAGE_METERS = {"claude_usage", "agy"}
# The meters of a `credit` pool: OpenCode's per-model cost against a ceiling,
# and a provider's own prepaid balance (DeepSeek).
CREDIT_METERS = {"opencode_cost", "deepseek_balance"}
POOL_METERS = USAGE_METERS | CREDIT_METERS | {"availability_mark",
                                              "opencode_go"}
# Spend each subscription fully: docs/plan/process.md, rule-pace-claude-quota.
DEFAULT_TARGET = 95
UNDER_MARGIN = 10
# The pace is the slope of the last day of readings (the design, "How on
# track is computed").
PACE_WINDOW = DAY
# Foreman runs idle longer than a day are history, not the day's picture.
RUN_LISTED = DAY
LANDED_DAYS = 7
# The design's table for the paid credit: "near" is within $10 of the ceiling.
CREDIT_NEAR_USD = 10
# An OpenCode session with no outcome and no update for this long is not
# counted as busy. NVIDIA calls took 45 s to 4 min on 2026-10-23
# (OPENCODE.local.md), so a quarter of an hour is several of them.
SESSION_SILENT = datetime.timedelta(minutes=15)
SERVERS = ["yubaba", "totoro", "nvidia"]
# A "running" ledger row older than this is a row nobody closed.
LEDGER_RUNNING_MAX = DAY
# What fits a screen beside the other panels.
COST_STEPS_SHOWN = 12
ANOMALIES_SHOWN = 10
FINDINGS_STEPS_SHOWN = 10
TRIAL_ROWS_SHOWN = 8
# What fits a terminal screen beside the other panels.
NEXT_SHOWN = 8
LANDED_STEPS_SHOWN = 12
LANDED_COMMITS_SHOWN = 3
OPENCODE_PER_LANE = 3
TITLE_CHARS = 60
TITLE_WIDTH = 60
AWAITING_MERGE = "awaiting merge (orchestrator)"
# Bounds a wedged OpenCode service: a request cannot say it is stuck (1.11).
OPENCODE_TIMEOUT = 30
# Bounds a wedged wake script: a script that is stuck cannot say so (1.11), and
# the refresh holds the dashboard lock while it waits. Measured: three wakes
# of ~/.config/dcfs/wake-orchestrator.sh (a headless `claude -p --model haiku`
# sending one message) took 10.6 to 11.5 s on 2026-10-24; 300 s is 26 times the
# slowest.
WAKE_TIMEOUT = 300
EMPTY_FOLLOWUPS = {"fired": [], "open": [], "closed": 0}
# A liveness check runs every 2 h; a reading older than that plus 1 h of slack
# is shown STALE, so a skipped run is visible but a slow one is not.
LIVENESS_STALE = datetime.timedelta(hours=3)
EMPTY_LIVENESS = {"checked_at": None, "foremen": [], "pools": [],
                  "escalations": []}
FOREMAN_STATES = {"alive", "moving", "quiet", "paused", "retired"}
POOL_PLANS = {"on", "off"}
# A row the open follow-ups panel lists is open by followups.is_open (the
# status word is empty or "open"), the one definition of open in the tree
# (docs/rules/style/one-way-to-do-each-thing.md); every other row counts as
# closed by its status word and is shown as one count, not listed (russ,
# 2026-10-24: closed rows counted, none listed).
# How much of a row's `what` the panel quotes, ellipsis included (russ,
# 2026-10-24: "the first ~100 characters"); the wake message keeps its own
# cut, followups.WHAT_CHARS.
FOLLOWUP_WHAT_CHARS = 100
# The state of a fired row that no running foreman run names and whose
# trigger fired more than NOT_DISPATCHED_AFTER_DAYS days ago: the case russ
# wants the panel to catch (russ, 2026-10-24, after a row sat undispatched
# for hours).
NOT_DISPATCHED = "fired, not dispatched"
# A fired row with no run naming it flags once its trigger fired more than
# this many days ago (russ, 2026-10-24: flag a row "fired for more than a
# day" that is not in flight).
NOT_DISPATCHED_AFTER_DAYS = 1

FOREMAN_VALUE_FLAGS = {
    "--model", "--review-model", "--out", "--agy-bin", "--git-bin",
    "--backend", "--effort", "--claude-bin", "--claude-usage-cmd", "--parent",
    "--min-weekly-pct",
}


class CollectorError(Exception):
    """A source could not be read; the message goes to `errors`."""


# The failures a collector can reach: a command that failed (CollectorError),
# a chain or availability file that is wrong (ChainError),
# a file that is missing or unreadable (OSError), text or JSON or TOML that is
# malformed (ValueError), and JSON that lacks a key or has another shape
# (KeyError, TypeError, AttributeError).
COLLECT_ERRORS = (CollectorError, model_chain.ChainError, OSError, ValueError,
                  KeyError, TypeError, AttributeError)

# The programs the dashboard runs. pools.toml may give each one's path; one
# it does not name is looked up on PATH, and a systemd user service's PATH is
# the user instance's (environment.d(5)), not the login shell's.
TOOLS = ("opencode", "claude", "agy", "git", "python3")


class MissingTool(CollectorError):
    """A program the dashboard runs was not found.

    Every command of the tool fails the same way, so refresh names it once
    (`Env.missing`) instead of in each section that ran it.
    """

    def __init__(self, name, program):
        super().__init__(
            '%s not found (looked up as "%s"); fix: set `%s = "/path"` in '
            "pools.toml, or put it on PATH" % (name, program, name))


def add_error(state, prefix, e):
    """Adds "prefix: e" to the errors; a missing tool is refresh's to name."""
    if not isinstance(e, MissingTool):
        state["errors"].append("%s: %s" % (prefix, e))


@dataclasses.dataclass
class Env(lanes.Env):
    lane_roots: list = dataclasses.field(default_factory=list)
    foreman_runs: str = ""
    availability: str = ""
    pools_path: str = ""
    chains: str = ""
    trial_draft: str = ""
    read_meters: bool = False
    # {tool: path} from pools.toml (TOOLS).
    tools: dict = dataclasses.field(default_factory=dict)
    # {tool: message} of the tools not found in this refresh.
    missing: dict = dataclasses.field(default_factory=dict)
    # Returns the opencode_go.GoStatus or raises GoMeterError; None reads the
    # console with the credential under the home directory.
    go_meter: object = None
    # Returns the balance/spend dict; None uses credentials under HOME.
    openrouter_meter: object = None
    # Returns {"balance", "balance_source"} or raises; None uses credentials
    # under HOME.
    deepseek_meter: object = None
    # The wake script, and the file of the follow-ups it was already run for;
    # an empty script wakes no one (followups.wake_new).
    wake_script: str = ""
    followups_attempted: str = ""
    # (argv, timeout) -> (status, output); raises subprocess.TimeoutExpired.
    # The default kills the script's whole process group on a timeout.
    wake_run: object = followups.run_in_own_group

    @classmethod
    def from_environ(cls, environ):
        plain = lanes.Env.from_environ(environ)
        home = environ.get("HOME", "/")
        values = {f.name: getattr(plain, f.name)
                  for f in dataclasses.fields(lanes.Env)}
        cache = os.path.join(home, ".cache", "dcfs")
        return cls(
            **values,
            lane_roots=[plain.lanes_root,
                        os.path.join(home, "Sources", "dircachefs-lanes")],
            foreman_runs=os.path.join(cache, "foreman-runs"),
            availability=os.path.join(cache, "model_availability.json"),
            pools_path=environ.get("DCFS_POOLS", os.path.join(
                home, ".config", "dcfs", "pools.toml")),
            chains=model_chain.chains_path(None, environ),
            trial_draft=os.path.join(home, ".cache", "dcfs-trial",
                                     "dec-scores-draft.md"),
            wake_script=os.path.join(home, ".config", "dcfs",
                                     "wake-orchestrator.sh"),
            followups_attempted=os.path.join(
                cache, "followups-attempted.json"),
        )

    def plan_path(self, *parts):
        return os.path.join(self.main_repo, "docs", "plan", *parts)


def now_of(env):
    return lanes.get_current_datetime(env)


def mtime_of(path):
    return datetime.datetime.fromtimestamp(os.path.getmtime(path), UTC)


def run(env, cmd, environ=None, **kwargs):
    """The stdout of cmd; a failure becomes a CollectorError.

    cmd[0] is a tool's name, run from the path pools.toml gives it if any.
    `environ`, if given, is the command's environment.
    """
    name = cmd[0]
    program = env.tools.get(name, name)
    runner = env.runner or subprocess.run

    def run_program(argv, **run_kwargs):
        if environ is not None:
            # Not `env=` in run's own kwargs: run_meter takes `env` itself.
            run_kwargs["env"] = environ
        try:
            return runner(argv, **run_kwargs)
        except FileNotFoundError as e:
            # subprocess names the program when it is not found, and the
            # directory when a `cwd` is missing, which is another failure.
            # exec also names the program when its #! interpreter is
            # missing, but then the program itself is there to be found.
            if e.filename != program or shutil.which(program) is not None:
                raise
            missing = MissingTool(name, program)
            env.missing[name] = str(missing)
            raise missing from e

    err = io.StringIO()
    out = lanes.run_meter(
        [program, *cmd[1:]], run_program,
        dataclasses.replace(env, stderr=err),
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, **kwargs)
    if out is None:
        raise CollectorError(" ".join(err.getvalue().split()))
    return out


def git(env, repo, *args):
    return run(env, ["git", "-C", repo, *args])


def read_plan_file(env, *parts):
    return lanes.read_text(env.plan_path(*parts))


# ---- Pools -----------------------------------------------------------------


def expand_home(path, home):
    return home + path[1:] if path.startswith("~/") else path


def check_number(pool, key, index):
    value = pool.get(key)
    if value is not None and (isinstance(value, bool)
                              or not isinstance(value, (int, float))):
        raise ValueError("pool %d: %s must be a number" % (index, key))


def load_pools(path, home=None):
    """The pools config: {"lane_roots": [...], "pools": [...]}."""
    with open(path, "rb") as f:
        raw = tomllib.load(f)
    home = home or os.path.expanduser("~")
    pools = []
    seen = set()
    for index, pool in enumerate(raw.get("pool", []), 1):
        name = pool.get("name")
        if not isinstance(name, str) or not name:
            raise ValueError("pool %d: no name" % index)
        if name in seen:
            raise ValueError("pool %d: duplicate name %r" % (index, name))
        seen.add(name)
        if pool.get("kind") not in POOL_KINDS:
            raise ValueError("pool %r: kind must be one of %s"
                             % (name, sorted(POOL_KINDS)))
        if pool.get("meter") not in POOL_METERS:
            raise ValueError("pool %r: meter must be one of %s"
                             % (name, sorted(POOL_METERS)))
        if pool["meter"] in USAGE_METERS and not pool.get("reading"):
            raise ValueError("pool %r: %s needs `reading`, the panel row"
                             % (name, pool["meter"]))
        if pool["meter"] == "availability_mark" and not pool.get("mark"):
            raise ValueError("pool %r: availability_mark needs `mark`" % name)
        if (pool["meter"] == "opencode_go"
                and pool.get("window") not in opencode_go.WINDOWS):
            raise ValueError("pool %r: opencode_go needs `window`, one of %s"
                             % (name, list(opencode_go.WINDOWS)))
        for key in ("target", "window_days", "cap_5h", "cap_week"):
            check_number(pool, key, index)
        if (pool["kind"] == "credit") != (pool["meter"] in CREDIT_METERS):
            raise ValueError(
                'pool %r: kind = "credit" and a credit meter (%s) go '
                'together (a first-slice config with kind = "monthly" must '
                'say kind = "credit")' % (name, ", ".join(sorted(
                    CREDIT_METERS))))
        if pool["meter"] == "opencode_cost":
            check_credit(pool, index)
        elif pool["meter"] == "deepseek_balance" and (
                not isinstance(pool.get("provider"), str)
                or not pool["provider"]):
            raise ValueError("pool %r: a credit needs `provider`" % name)
        pools.append(dict(pool))
    servers = raw.get("servers", SERVERS)
    if (not isinstance(servers, list)
            or not all(isinstance(n, str) and n for n in servers)):
        raise ValueError("servers must be a list of provider names")
    tools = {}
    for name in TOOLS:
        if name not in raw:
            continue
        if not isinstance(raw[name], str) or not raw[name]:
            raise ValueError("%s must be the path of the program" % name)
        tools[name] = expand_home(raw[name], home)
    return {"lane_roots": [expand_home(r, home)
                           for r in raw.get("lane_roots", [])],
            "pools": pools, "servers": servers, "tools": tools}


def check_time(pool, key):
    try:
        return base.parse_time(pool[key])
    except (ValueError, TypeError, KeyError) as e:
        raise ValueError("pool %r: %s is not a time: %r"
                         % (pool["name"], key, pool.get(key))) from e


def check_credit(pool, index):
    """The keys a paid-credit pool needs (see testdata/pools.example.toml)."""
    name = pool["name"]
    if not isinstance(pool.get("provider"), str) or not pool["provider"]:
        raise ValueError("pool %r: a credit needs `provider`" % name)
    for key in ("ceiling_usd", "stop_usd"):
        check_number(pool, key, index)
    for key in ("ceiling_usd", "period_start", "period_end"):
        if key not in pool:
            raise ValueError("pool %r: a credit needs `%s`" % (name, key))
    start = check_time(pool, "period_start")
    end = check_time(pool, "period_end")
    if end <= start:
        raise ValueError("pool %r: period_end is not after period_start"
                         % name)
    if ("stop_usd" in pool) != ("stop_at" in pool):
        raise ValueError("pool %r: stop_usd and stop_at go together" % name)
    if "stop_at" in pool and not start <= check_time(pool, "stop_at") < end:
        raise ValueError("pool %r: stop_at is outside the period" % name)
    if "paused_until" in pool:
        check_time(pool, "paused_until")


def env_home(env):
    return env.environ.get("HOME") or os.path.expanduser("~")


def config_or_defaults(env):
    """{"lane_roots", "servers", "tools"} of the config; the defaults if it is
    unusable.

    A broken config is reported by the pools collector, and must not also
    hide the lanes and the servers.
    """
    try:
        config = load_pools(env.pools_path, env_home(env))
    except (OSError, ValueError):
        return {"lane_roots": env.lane_roots, "servers": SERVERS, "tools": {}}
    return {"lane_roots": config["lane_roots"] or env.lane_roots,
            "servers": config["servers"], "tools": config["tools"]}


def lane_roots(env):
    return config_or_defaults(env)["lane_roots"]


def judge_pool(pool, reading, history, mark, now):
    """One pool's row of `pools`: its reading and whether it is on track.

    `reading` is {"used_pct", "resets", "read_at"} or None, `history` the
    pool's earlier {"when", "used_pct"} readings, `mark` its entry of
    model_availability.json or None. Percentages are of the pool's window.
    """
    out = {
        "name": pool["name"], "kind": pool["kind"], "meter": pool["meter"],
        "status": "", "used_pct": None, "resets": None, "read_at": None,
        "window_start": None, "target": pool.get("target", DEFAULT_TARGET),
        "pace_per_day": None, "projected": None, "need_per_day": None,
        "spare": None, "dry_at": None, "note": "", "source": "",
        "unit": "%", "used_usd": None, "ceiling_usd": None,
        "balance_usd": None,
    }
    out["provider"] = pool.get("provider") or pool.get("mark")
    # A mark with no end stands until cleared (model_chain.Availability).
    marked = mark is not None and (
        mark["until"] is None or base.parse_time(mark["until"]) > now)
    if pool["meter"] == "deepseek_balance":
        judge_balance(out, reading, mark if marked else None)
    elif pool["kind"] == "credit":
        judge_credit(out, pool, reading, mark if marked else None, now)
    elif pool["kind"] == "daily":
        judge_daily(out, mark if marked else None, now)
    elif marked:
        out.update(status="paused", note="%s, until %s"
                   % (mark.get("reason", "marked unavailable"),
                      mark["until"] or "cleared"))
        if reading is not None:
            out.update(used_pct=reading["used_pct"])
    elif reading is None:
        out["status"] = ("unmetered" if pool["meter"] == "availability_mark"
                         else "no reading")
    else:
        judge_window(out, pool, reading, history, now)
    return out


def judge_credit(out, pool, reading, mark, now):
    """The paid credit: dollars spent against a ceiling, within one period.

    `reading` is {"spend_usd", "read_at", "note"} or None. The pool is
    paused by a mark or by `paused_until`, whatever it has spent.
    """
    ceiling = pool["ceiling_usd"]
    out.update(unit="$", ceiling_usd=ceiling, window_start=pool["period_start"],
               resets=pool["period_end"])
    if reading is not None:
        spend = reading["spend_usd"]
        out.update(used_usd=spend, used_pct=spend / ceiling * 100,
                   read_at=reading["read_at"], note=reading["note"])
    until = pool.get("paused_until")
    if mark is not None:
        out.update(status="paused", note="%s, until %s"
                   % (mark.get("reason", "marked unavailable"),
                      mark["until"] or "cleared"))
    elif until is not None and base.parse_time(until) > now:
        out.update(status="paused", note=" ".join(
            ["paused until %s." % until, out["note"]]).strip())
    elif reading is None:
        out["status"] = "no reading"
    elif base.parse_time(pool["period_end"]) <= now:
        out["status"] = "reset passed"
    elif reading["spend_usd"] >= ceiling:
        out["status"] = "exhausted"
    elif reading["spend_usd"] >= ceiling - CREDIT_NEAR_USD:
        out["status"] = "near"
    else:
        out["status"] = "ok"


def judge_balance(out, reading, mark):
    """A prepaid balance: dollars left, with no ceiling or period.

    `reading` is {"balance_usd", "read_at", "source"} or None. A standing
    mark (foreman's refusal when the balance cannot cover a job) pauses the
    pool, whatever the balance is.
    """
    out["unit"] = "$"
    if reading is not None:
        out.update(balance_usd=reading["balance_usd"],
                   read_at=reading["read_at"])
    if mark is not None:
        out.update(status="paused", note="%s, until %s" % (
            mark.get("reason", "marked unavailable"),
            mark["until"] or "cleared"))
    elif reading is None:
        out["status"] = "no reading"
    elif reading["balance_usd"] <= 0:
        out["status"] = "exhausted"
    else:
        out["status"] = "ok"


def judge_daily(out, mark, now):
    midnight = now.astimezone(UTC).replace(
        hour=0, minute=0, second=0, microsecond=0)
    out.update(window_start=base.fmt(midnight), resets=base.fmt(midnight + DAY))
    if mark is not None:
        out.update(status="spent", note="%s, until %s"
                   % (mark.get("reason", "marked unavailable"),
                      mark["until"] or "cleared"))
        return
    left = (midnight + DAY - now).total_seconds() / 3600
    out.update(status="unused", note="%.1f h left before UTC midnight" % left)


def pace_of(history, reading, start, now, used, elapsed_days):
    """Percent points per day: the last day's slope, else the window's mean."""
    read_at = base.parse_time(reading["read_at"])
    recent = sorted(
        (base.parse_time(h["when"]), h["used_pct"]) for h in history
        if max(start, now - PACE_WINDOW) <= base.parse_time(h["when"])
        < read_at)
    if recent:
        span = (read_at - recent[0][0]) / DAY
        return max(0.0, (used - recent[0][1]) / span)
    if elapsed_days <= 0:
        return 0.0
    return max(0.0, used / elapsed_days)


def judge_window(out, pool, reading, history, now):
    used = reading["used_pct"]
    out.update(used_pct=used, resets=reading["resets"],
               read_at=reading["read_at"])
    if reading["resets"] is None:
        # A Go five-hour window begins at its first use (opencode_go.Window).
        out["status"] = "available"
        return
    resets = base.parse_time(reading["resets"])
    if resets <= now:
        out["status"] = "reset passed"
        return
    if pool["kind"] == "session":
        out["status"] = "exhausted" if used >= 100 else "available"
        return
    window_days = pool.get(
        "window_days", base.DEFAULT_WINDOW_DAYS[pool["kind"]])
    # A meter that says where its window began is not second-guessed by a
    # fixed length: a Go billing month is as long as the calendar month.
    start = (base.parse_time(reading["starts"]) if reading.get("starts")
             else resets - datetime.timedelta(days=window_days))
    out["window_start"] = base.fmt(start)
    if not start <= now:
        out["status"] = "no window"
        return
    if used >= 100:
        out["status"] = "exhausted"
        return
    target = out["target"]
    days_left = (resets - now) / DAY
    elapsed = (now - start) / DAY
    pace = pace_of(history, reading, start, now, used, elapsed)
    projected = used + pace * days_left
    out.update(pace_per_day=pace, projected=projected,
               need_per_day=max(0.0, (target - used) / days_left))
    # A plan that caps spending per week and per 5 hours may be unable to
    # reach the target in the time left, whatever the pace.
    ceilings = [100 - used]
    if "cap_week" in pool:
        ceilings.append(pool["cap_week"] * days_left / 7)
    if "cap_5h" in pool:
        ceilings.append(pool["cap_5h"] * days_left * 24 / 5)
    if min(ceilings) < target - used:
        out.update(status="cannot finish", note=(
            "at most %.0f more points can be spent before the reset; %.0f "
            "are needed" % (min(ceilings), target - used)))
    elif projected < target - UNDER_MARGIN:
        out.update(status="under", spare=target - projected)
    elif projected > 100:
        out.update(status="over", dry_at=base.fmt(
            now + datetime.timedelta(days=(100 - used) / pace)))
    else:
        out["status"] = "on track"


def meter_candidates(env, state):
    """(read time, source, rows) for every reading there is, oldest first.

    Foreman records the panels around each run and dashboard_lanes.py keeps
    quota.json, so a reading is usually already on disk; the file's
    modification time is when it was read. With --read-meters a live reading
    joins them.
    """
    found = []
    if os.path.isdir(env.foreman_runs):
        for run_name in sorted(os.listdir(env.foreman_runs)):
            for name in ("usage.before", "usage.after"):
                path = os.path.join(env.foreman_runs, run_name, name)
                if os.path.isfile(path):
                    read = mtime_of(path)
                    found.append((read, "foreman %s/%s" % (run_name, name),
                                  parse_panels(env, lanes.read_text(path),
                                               read)))
    found.extend(rate_limit_candidates(env))
    quota = env.path("quota.json")
    if os.path.isfile(quota):
        found.append((mtime_of(quota), "quota.json",
                      lanes.load_json(quota, [])))
    if env.read_meters:
        now = now_of(env)
        # The deadlines are dashboard_lanes.quota's: the meters cannot say
        # they are stuck, and agy has timed out at 120 s (style 1.11).
        usage_cmd = ["python3", "-I", "tools/agents/claude_usage.py"]
        if "claude" in env.tools:
            usage_cmd += ["--claude", env.tools["claude"]]
        for source, cmd, kwargs in (
                ("live claude_usage", usage_cmd,
                 {"cwd": env.main_repo, "timeout": 90}),
                # The prompt is the -p argument (agy --help); an open stdin
                # can hang.
                ("live agy", ["agy", "-p", "/usage"],
                 {"timeout": 120, "stdin": subprocess.DEVNULL})):
            try:
                found.append((now, source,
                              parse_panels(env, run(env, cmd, **kwargs),
                                           now)))
            except CollectorError as e:
                add_error(state, "pools", e)
    return sorted(found, key=lambda c: c[0])


# The windows of a rate_limit_event, by the pool whose panel row they replace
# (foreman.rate_limit_reading says where the names come from).
RATE_LIMIT_POOLS = {"five_hour": "Claude session", "seven_day": "Claude week"}


def rate_limit_candidates(env):
    """(read time, source, rows) for the rate_limit_event of each session.

    Foreman records the last rate_limit_event of every claude session in the
    run's tokens.json, with when it read it. Claude Code's own figure of the
    plan's use, a fraction of each window, is the authoritative reading;
    the panel is the fallback when no such session is newer.
    """
    found = []
    if not os.path.isdir(env.foreman_runs):
        return found
    for run_name in sorted(os.listdir(env.foreman_runs)):
        path = os.path.join(env.foreman_runs, run_name, "tokens.json")
        if not os.path.isfile(path):
            continue
        for session in lanes.load_json(path, {}).get("sessions", []):
            reading = session.get("rate_limit")
            if not reading:
                continue
            rows = [{"pool": RATE_LIMIT_POOLS[kind],
                     "used_pct": round(window["utilization"] * 100, 1),
                     "resets": base.fmt(datetime.datetime.fromtimestamp(
                         window["resets_at"], UTC))}
                    for kind, window in reading["windows"].items()
                    if kind in RATE_LIMIT_POOLS]
            found.append((base.parse_time(reading["read_at"]),
                          "foreman %s/tokens.json rate_limit_event (%s)"
                          % (run_name, session["name"]), rows))
    return found


def parse_panels(env, text, read):
    """The usage rows in a panel read at `read`.

    A reset time like "6:20am" means the next one after the reading, so the
    parser's clock is the reading's, not now.
    """
    at = dataclasses.replace(env, now=lambda: base.fmt(read),
                             stderr=io.StringIO())
    return lanes.parse_claude_usage(text, at) + lanes.parse_agy_usage(text)


def newest_reading(candidates, row_name):
    for read, source, rows in reversed(candidates):
        for row in rows:
            if row.get("pool") == row_name:
                return {"used_pct": row["used_pct"], "resets": row["resets"],
                        "read_at": base.fmt(read), "source": source}
    return None


def vet_reading(env, state, pool, reading, history):
    """Keeps small falls with a note; replaces larger misreads with history."""
    if pool["kind"] not in ("weekly", "monthly") or reading is None:
        return reading
    err = io.StringIO()
    budget = [{"when": h["when"], "actual": h["used_pct"]} for h in history]
    if lanes.week_reading_ok(budget, reading,
                             dataclasses.replace(env, stderr=err),
                             pool=pool["name"]):
        if err.getvalue():
            return dict(reading, note=" ".join(err.getvalue().split()))
        return reading
    state["errors"].append("pools: %s" % " ".join(err.getvalue().split()))
    if not history:
        return None
    last = max(history, key=lambda h: h["when"])
    return {"used_pct": last["used_pct"], "resets": last["resets"],
            "read_at": last["when"], "source": "history"}


STATS_CMD = ["opencode", "api", "get", "/api/experimental/session/stats"]


def read_stats(env):
    """(the window's start, {provider: dollars}) from OpenCode's stats.

    The window is the stats' `range`: it starts at the first session the
    store holds and never resets, so it is not a billing period.
    """
    data = json.loads(run(env, STATS_CMD, timeout=OPENCODE_TIMEOUT))["data"]
    costs = {}
    for m in data["models"]:
        provider = m["model"]["providerID"]
        costs[provider] = costs.get(provider, 0.0) + m["cost"]
    return base.fmt(from_millis(data["range"]["from"])), costs


def credit_windows(readings):
    """{window start: its readings, oldest first}, for one provider."""
    windows = {}
    for r in sorted(readings, key=lambda r: base.parse_time(r["when"])):
        windows.setdefault(r["from"], []).append(r)
    return windows


def window_base(rows, since, pool):
    """(the reading a window's growth is counted from, how), or None.

    The reading is None for a window that began inside the period, which
    counts from zero. None altogether is a window that has no reading past
    the recorded stop yet.
    """
    start = base.parse_time(pool["period_start"])
    if "stop_at" in pool:
        stop_at = base.parse_time(pool["stop_at"])
        later = [r for r in rows if base.parse_time(r["when"]) >= stop_at]
        if not later:
            return None
        return later[0], "since the first reading after it"
    before = [r for r in rows if base.parse_time(r["when"]) <= start]
    if before:
        return before[-1], "since the period began"
    if base.parse_time(since) >= start:
        return None, "since the window began"
    return rows[0], ("since its first reading, the spend before it is not "
                     "counted")


def credit_spend(readings, pool):
    """(the period's spend in dollars, how it was reached) for a credit.

    `readings` are the provider's {"when", "cost", "from"}: the stats' running
    total for the provider at `when`, over the window that began at `from`. A
    window's total is a difference between two readings: against the last one
    at or before the period start, or against zero for a window that began
    inside the period, or against its first reading when neither is known (the
    spend before it is then not counted). With a recorded stop the spend is
    that figure plus the growth after the first reading past the stop, since a
    session's cost covers its whole life and cannot be cut at the stop. A
    window that restarted adds to the spend before it.
    """
    stop_at = base.parse_time(pool["stop_at"]) if "stop_at" in pool else None
    spend = pool["stop_usd"] if stop_at else 0.0
    parts = ["$%.2f recorded at the stop (%s)" % (pool["stop_usd"],
                                                  pool["stop_at"])
             ] if stop_at else []
    for since, rows in credit_windows(readings).items():
        found = window_base(rows, since, pool)
        if found is None:
            continue
        opening, how = found
        grown = rows[-1]["cost"] - (opening["cost"] if opening else 0.0)
        spend += grown
        when = opening["when"] if opening else since
        parts.append("%s$%.2f %s (%s)" % ("+ " if parts else "", grown, how,
                                         when))
    return spend, " ".join(parts)


def credit_reading(env, state, pool, cache, now):
    """The credit's {"spend_usd", "read_at", "note", "source"}, or None."""
    if "stats" not in cache:
        try:
            cache["stats"] = read_stats(env)
        except COLLECT_ERRORS as e:
            add_error(state, "pools: credit stats", e)
            cache["stats"] = None
    if cache["stats"] is None:
        return None
    since, costs = cache["stats"]
    provider = pool["provider"]
    cost = costs.get(provider, 0.0)
    when = base.fmt(now)
    mine = [r for r in cache["history"] if r["provider"] == provider]
    if not any(r["when"] == when for r in mine):
        reading = {"provider": provider, "when": when, "cost": cost,
                   "from": since}
        cache["history"].append(reading)
        mine.append(reading)
    spend, how = credit_spend(mine, pool)
    note = ("%s. OpenCode's stats show $%.2f for %s since %s; that total is "
            "not the period's spend: its window does not begin with the "
            "period." % (how, cost, provider, since))
    return {"spend_usd": spend, "read_at": when, "note": note,
            "source": "opencode api get /api/experimental/session/stats"}


def trim_credit_history(history, pools):
    """Keeps what credit_spend reads: each window's newest reading and the
    reading each pool counts it from.

    Every refresh adds a reading, and a foreman run ends in one, so anything
    else would grow for the whole period.
    """
    kept = {}
    for pool in pools:
        mine = [r for r in history if r["provider"] == pool["provider"]]
        for since, rows in credit_windows(mine).items():
            found = window_base(rows, since, pool)
            for r in [rows[-1]] + ([found[0]] if found and found[0] else []):
                kept[(r["provider"], r["when"], r["from"])] = r
    return sorted(kept.values(), key=lambda r: base.parse_time(r["when"]))


def read_go_meter(env, state, pools):
    """The Go status once for every pool of it; None if there is no such pool
    or the console could not be read (one line in `errors`, the pools show
    "no reading")."""
    if not any(p["meter"] == "opencode_go" for p in pools):
        return None
    read = env.go_meter or (lambda: opencode_go.read_status(
        opencode_go.db_path(env_home(env))))
    try:
        return read()
    except opencode_go.GoMeterError as e:
        add_error(state, "pools", e)
        return None


def go_reading(status, pool, now):
    """The pool's window of the Go status, as a pool reading."""
    window = status.windows[pool["window"]]
    return {"used_pct": window.percent,
            "resets": base.fmt(window.resets) if window.resets else None,
            "starts": base.fmt(window.starts) if window.starts else None,
            "read_at": base.fmt(now),
            "source": "opencode.ai/console/api/go/status"}


def deepseek_reading(env, state):
    """The DeepSeek balance as a pool reading, or None.

    refresh --read-meters (or an injected meter) reads the balance; otherwise
    the newest snapshot of a foreman run (deepseek.json) stands. A failed
    read shows no balance rather than an old one as current.
    """
    snapshot = {}
    if os.path.isdir(env.foreman_runs):
        for run in sorted(os.listdir(env.foreman_runs)):
            found = lanes.load_json(os.path.join(
                env.foreman_runs, run, 'deepseek.json'), {})
            if (found.get('balance') is not None
                    and found.get('read_at', '') >= snapshot.get('read_at', '')):
                snapshot = found
    if env.read_meters or env.deepseek_meter is not None:
        read = env.deepseek_meter or (
            lambda: openrouter_meter.read_deepseek_status(
                openrouter_meter.db_path(env_home(env))))
        try:
            snapshot = dict(read(), read_at=base.fmt(now_of(env)))
        except openrouter_meter.OpenrouterMeterError as e:
            add_error(state, 'DeepSeek', e)
            snapshot = {}
        except Exception as e:
            add_error(state, 'DeepSeek', type(e).__name__)
            snapshot = {}
    if snapshot.get('balance') is None:
        return None
    return {"balance_usd": snapshot['balance'], "read_at": snapshot['read_at'],
            "source": "api.deepseek.com/user/balance"}


def collect_openrouter(env, state):
    """Provider dollars; refresh --read-meters reads them, otherwise cached.

    The current mix is the jobs completed during the ledger's current UTC
    day, each weighted once. No client-side price estimates enter the mix.
    """
    section = lanes.load_json(env.path('state.json'), {}).get('openrouter', {})
    section = dict(section)
    if os.path.isdir(env.foreman_runs):
        for run in sorted(os.listdir(env.foreman_runs)):
            snapshot = lanes.load_json(os.path.join(
                env.foreman_runs, run, 'openrouter.json'), {})
            if (snapshot.get('balance') is not None
                    and snapshot.get('read_at', '')
                    >= section.get('read_at', '')):
                section = snapshot
    if env.read_meters or env.openrouter_meter is not None:
        read = env.openrouter_meter or (lambda: openrouter_meter.read_status(
            openrouter_meter.db_path(env_home(env))))
        try:
            section = dict(read(), read_at=base.fmt(now_of(env)))
        except openrouter_meter.OpenrouterMeterError as e:
            add_error(state, 'OpenRouter', e)
            section = {}
        except Exception as e:
            add_error(state, 'OpenRouter', type(e).__name__)
            section = {}
    costs = []
    today = now_of(env).astimezone(datetime.timezone.utc).date()
    for row in read_ledger(env):
        notes = row['notes']
        if ('cost_source=openrouter balance delta' not in notes
                or not row['dispatched']
                or base.parse_time(row['dispatched']).date() != today):
            continue
        found = re.search(r'(?:^|[;\s])cost_usd=(-?[\d.]+)(?:;|$)', notes)
        if found:
            cost = float(found.group(1))
            if cost >= 0:
                costs.append(cost)
    mean = sum(costs) / len(costs) if costs else None
    section['jobs_left'] = (max(0, int((section['balance']
        - openrouter_meter.BALANCE_FLOOR) / mean))
        if section.get('balance') is not None and mean else None)
    section['mix_jobs'] = len(costs)
    return section


def openrouter_line(state):
    section = state.get('openrouter', {})
    if section.get('balance') is None:
        return 'OpenRouter: no reading (refresh --read-meters)'
    jobs = section['jobs_left']
    return ('OpenRouter: balance $%.2f (%s), spent today $%.2f (UTC), '
            'jobs left at current mix: %s (above $10 floor; %d jobs today; '
            'overlapping runs include shared spending); read %s' % (
                section['balance'], section['balance_source'],
                section['usage_daily'], '?' if jobs is None else jobs,
                section['mix_jobs'], section['read_at']))


def collect_pools(env, state):
    config = load_pools(env.pools_path, env_home(env))
    now = now_of(env)
    marks = {}
    marks_read = None
    if os.path.isfile(env.availability):
        marks = lanes.load_json(env.availability, {}).get("marks", {})
        marks_read = base.fmt(mtime_of(env.availability))
    history_path = env.path("pools_history.json")
    history = [h for h in lanes.load_json(history_path, [])
               if base.parse_time(h["when"]) >= now - lanes.WEEK]
    candidates = meter_candidates(env, state)
    go = read_go_meter(env, state, config["pools"])
    rows = []
    additions = []
    credits = [p for p in config["pools"] if p["meter"] == "opencode_cost"]
    cache = {"history": lanes.load_json(env.path("credit_history.json"), [])}
    deepseek = []
    for pool in config["pools"]:
        mine = [h for h in history if h["pool"] == pool["name"]]
        reading = None
        if pool["meter"] == "deepseek_balance":
            if not deepseek:
                deepseek.append(deepseek_reading(env, state))
            reading = deepseek[0]
        elif pool["kind"] == "credit":
            reading = credit_reading(env, state, pool, cache, now)
        elif pool["meter"] in USAGE_METERS:
            reading = vet_reading(env, state, pool,
                                  newest_reading(candidates, pool["reading"]),
                                  mine)
            if (reading is not None and reading["source"] != "history"
                    and not any(h["when"] == reading["read_at"]
                                for h in mine)):
                additions.append({
                    "pool": pool["name"], "when": reading["read_at"],
                    "used_pct": reading["used_pct"],
                    "resets": reading["resets"]})
        elif pool["meter"] == "opencode_go" and go is not None:
            reading = go_reading(go, pool, now)
            # The history serves the pace of a window with a reset; a
            # five-hour window not begun has neither.
            if (reading["resets"] is not None
                    and not any(h["when"] == reading["read_at"]
                                for h in mine)):
                additions.append({
                    "pool": pool["name"], "when": reading["read_at"],
                    "used_pct": reading["used_pct"],
                    "resets": reading["resets"]})
        # foreman marks a provider whose balance cannot cover a job by the
        # provider's name.
        mark_key = (pool["provider"] if pool["meter"] == "deepseek_balance"
                    else pool.get("mark"))
        row = judge_pool(pool, reading, mine, marks.get(mark_key), now)
        if reading is not None:
            row["source"] = reading["source"]
            if reading.get("note") and pool["kind"] != "credit":
                row["note"] = " ".join(
                    filter(None, (row["note"], reading["note"])))
        elif pool["meter"] == "availability_mark":
            row.update(source="model_availability.json", read_at=marks_read)
        rows.append(row)
    lanes.write_atomic(history_path, json.dumps(history + additions,
                                                indent=2) + "\n")
    if credits:
        lanes.write_atomic(env.path("credit_history.json"), json.dumps(
            trim_credit_history(cache["history"], credits), indent=2) + "\n")
    return rows


# ---- Lanes, foremen, OpenCode ----------------------------------------------


def parse_foreman_argv(argv):
    """The options of a `foreman.py` command line, or None for any other.

    Positional arguments are STEP LANE BRANCH PROMPT_FILE, and with
    --read-only STEP DIR PROMPT_FILE. A flag foreman gains later that takes a
    value must be added to FOREMAN_VALUE_FLAGS or its value reads as a
    positional argument.
    """
    if not argv or not os.path.basename(argv[0]).startswith("python"):
        return None
    for index, arg in enumerate(argv[1:4], 1):
        if os.path.basename(arg) == "foreman.py":
            break
    else:
        return None
    positional = []
    options = {}
    flags = set()
    rest = iter(argv[index + 1:])
    for arg in rest:
        if not arg.startswith("--"):
            positional.append(arg)
            continue
        name, equals, value = arg.partition("=")
        if name in FOREMAN_VALUE_FLAGS:
            options[name] = value if equals else next(rest, "")
        else:
            flags.add(name)
    read_only = "--read-only" in flags
    mode = "orchestrator"
    if read_only:
        mode = "read-only"
    elif "--single" in flags:
        mode = "single"
    positional += [""] * 3
    return {
        "step": positional[0], "lane": positional[1],
        "branch": "" if read_only else positional[2], "mode": mode,
        "backend": options.get("--backend", "auto"),
        "model": options.get("--model", ""),
        "effort": options.get("--effort", ""),
        "parent": options.get("--parent", ""),
        "out": options.get("--out", ""),
    }


def process_started(env, pid, boot):
    """When the process started, or None if it is gone.

    The time is field 22 of /proc/PID/stat, in clock ticks since boot
    (proc(5)).
    """
    try:
        text = lanes.read_text(os.path.join(env.proc_root, pid, "stat"))
        ticks = int(text.rpartition(")")[2].split()[19])
    except (OSError, ValueError, IndexError):
        return None
    return base.fmt(boot + datetime.timedelta(
        seconds=ticks / os.sysconf("SC_CLK_TCK")))


def boot_time(env):
    for line in lanes.read_text(os.path.join(env.proc_root, "stat")
                                ).splitlines():
        if line.startswith("btime "):
            return datetime.datetime.fromtimestamp(int(line.split()[1]), UTC)
    raise ValueError("no btime in %s/stat" % env.proc_root)


def scan_foremen(env):
    """The running foreman processes, by /proc."""
    found = []
    boot = None
    for pid in sorted(os.listdir(env.proc_root)):
        if not pid.isdigit():
            continue
        try:
            with open(os.path.join(env.proc_root, pid, "cmdline"), "rb") as f:
                text = f.read().decode(errors="replace")
        except OSError:  # the process exited
            continue
        parsed = parse_foreman_argv(text.rstrip("\0").split("\0"))
        if parsed is None:
            continue
        if boot is None:
            boot = boot_time(env)
        parsed.update(pid=int(pid), started=process_started(env, pid, boot))
        found.append(parsed)
    return found


def newest_file_time(directory):
    times = [os.path.getmtime(os.path.join(directory, n))
             for n in os.listdir(directory)]
    if not times:
        return None
    return base.fmt(datetime.datetime.fromtimestamp(max(times), UTC))


def from_millis(millis):
    return datetime.datetime.fromtimestamp(millis / 1000, UTC)


def collect_opencode(env, state):
    """The newest page of OpenCode sessions, most recently updated first.

    The lanes list the subagents among them, the servers' busy state reads
    them all. A session has no `outcome` while it runs.
    """
    # The deadline bounds a wedged service: the request has no way to say it
    # is stuck (style 1.11).
    data = json.loads(run(env, ["opencode", "api", "get", "/api/session"],
                          timeout=OPENCODE_TIMEOUT))["data"]
    sessions = []
    for s in data:
        model = s.get("model", {})
        sessions.append({
            "id": s["id"], "agent": s.get("agent", ""),
            "subagent": bool(s.get("parentID")),
            "provider": model.get("providerID", ""),
            "model": model.get("id", ""), "variant": model.get("variant", ""),
            "created": base.fmt(from_millis(s["time"]["created"])),
            "updated": base.fmt(from_millis(s["time"]["updated"])),
            "open": "outcome" not in s,
            "directory": s["location"]["directory"],
            "title": s.get("title", "")[:TITLE_CHARS],
        })
    return sorted(sessions, key=lambda s: s["updated"], reverse=True)


def lane_checkouts(roots):
    found = []
    for position, root in enumerate(roots):
        if not os.path.isdir(root):
            continue
        for name in os.listdir(root):
            match = lanes.LANE_DIR.match(name)
            if match:
                found.append((int(match.group(1)), position, root, name))
    return sorted(found)


ALTERNATES = "GIT_ALTERNATE_OBJECT_DIRECTORIES"


def lane_commits(env, lane_path):
    """(the lane's HEAD, the environment that lets main's git read its
    objects), without writing anything in the main repository.

    A lane is its own repository and lacks main's newest commit, so the
    commits are counted in main, which reads the lane's objects through
    GIT_ALTERNATE_OBJECT_DIRECTORIES (git(1)); merge_lane does the same for
    its checks. Nothing but the runner writes the main repository
    (docs/plan/notes/lane-containment-deploy-2026-10-31.md): a fetch into main
    wrote refs there and fails on a read-only main.
    """
    head = git(env, lane_path, "rev-parse", "HEAD").strip()
    objects = git(env, lane_path, "rev-parse", "--path-format=absolute",
                  "--git-path", "objects").strip()
    # Appended to any the caller set, as merge_lane's objects_of does.
    saved = os.environ.get(ALTERNATES)
    return head, dict(os.environ, **{
        ALTERNATES: objects if not saved else saved + os.pathsep + objects})


def count_ahead(env, lane_path):
    """(commits on the lane's HEAD not on main, None) or (None, reason)."""
    try:
        head, reader = lane_commits(env, lane_path)
        return int(run(env, ["git", "-C", env.main_repo, "rev-list",
                             "--count", "main.." + head],
                       environ=reader)), None
    except (CollectorError, ValueError) as e:
        return None, str(e)


def step_prefix(subject):
    """The plan step a commit subject starts with: "25.94a: x" gives "25.94a".

    "" for a subject whose text before the first colon is no step (STEP_ID),
    such as "plan: x", "25: x" or "12.16/12.18: x": main has many subjects
    with such prefixes, so they would match unrelated work.
    """
    prefix, colon, _ = subject.partition(":")
    return prefix if colon and base.STEP_ID.fullmatch(prefix) else ""


def squash_merged(env, lane_path):
    """Whether main carries the step of every commit the lane is ahead by.

    A false match hides new work on a step main already carries, so the
    dashboard shows the lane idle. Each commit must match, not one, to keep
    false matches to branches whose every commit names a step main has. See
    tools/agents/README.md, "dashboard", for the rest.
    """
    head, reader = lane_commits(env, lane_path)
    branch = run(env, ["git", "-C", env.main_repo, "log", "--format=%s",
                       "main.." + head],
                 environ=reader).splitlines()
    on_main = {step_prefix(subject) for subject in
               git(env, env.main_repo, "log", "--format=%s",
                   "main").splitlines()}
    steps = {step_prefix(subject) for subject in branch}
    return "" not in steps and steps <= on_main


def lane_dirty(env, lane_path):
    try:
        return bool(git(env, lane_path, "status", "--porcelain").strip())
    except CollectorError:
        return None


def lane_workers(env, lane_path, foremen, agy, sessions):
    real = os.path.realpath(lane_path)
    workers = []
    for f in foremen:
        if f["lane"] and os.path.realpath(f["lane"]) == real:
            last = None
            if os.path.isdir(f["out"]):
                last = newest_file_time(f["out"])
            workers.append({
                "kind": "foreman", "pid": f["pid"], "step": f["step"],
                "backend": f["backend"], "model": f["model"],
                "effort": f["effort"], "mode": f["mode"],
                "started": f["started"], "last_activity": last,
                "out_dir": f["out"]})
    if real in agy:
        model, label = agy[real]
        effort = lanes.EFFORT_SUFFIX.match(model)
        workers.append({
            "kind": "agy", "label": label,
            "model": effort.group(1) if effort else model,
            "effort": effort.group(2) if effort else ""})
    # Sessions kept by the first slice have no `subagent`: all were.
    recent = [s for s in sessions if s.get("subagent", True)
              and (os.path.realpath(s["directory"]) == real
                   or os.path.realpath(s["directory"]).startswith(
                       real + os.sep))]
    for s in recent[:OPENCODE_PER_LANE]:
        workers.append({
            "kind": "opencode", "agent": s["agent"], "provider": s["provider"],
            "model": s["model"], "variant": s["variant"],
            "updated": s["updated"], "title": s["title"]})
    return workers


def collect_lanes(env, state):
    foremen = scan_foremen(env)
    agy = lanes.agy_processes(env)
    sessions = state.get("opencode", [])
    rows = []
    for _, _, root, name in lane_checkouts(lane_roots(env)):
        path = os.path.join(root, name)
        row = {"lane": name, "path": path, "root": root, "branch": "",
               "step": "", "ahead": None, "ahead_error": None,
               "dirty": None, "state": "idle",
               "workers": []}
        try:
            branch = lanes.lane_branch(path)
        except OSError:  # not a checkout: listed empty
            rows.append(row)
            continue
        row["branch"] = branch or ""
        row["step"] = lanes.step_of(branch) if branch else "detached"
        row["ahead"], row["ahead_error"] = count_ahead(env, path)
        row["dirty"] = lane_dirty(env, path)
        row["workers"] = lane_workers(env, path, foremen, agy, sessions)
        busy = any(w["kind"] in ("foreman", "agy") for w in row["workers"])
        if busy:
            row["state"] = "working"
        elif branch and branch != "main" and row["ahead"] is None:
            row["state"] = "unknown"
        elif branch and branch != "main" and row["ahead"] > 0:
            try:
                if not squash_merged(env, path):
                    row["state"] = AWAITING_MERGE
            except CollectorError as e:
                row["ahead_error"] = str(e)
                row["state"] = "unknown"
        rows.append(row)
    return rows


def collect_foremen(env, state):
    """Foreman runs: running by /proc, done by summary.md, else dead."""
    now = now_of(env)
    running = {os.path.realpath(f["out"]): f for f in scan_foremen(env)
               if f["out"]}
    runs = []
    if not os.path.isdir(env.foreman_runs):
        return runs
    for name in sorted(os.listdir(env.foreman_runs)):
        path = os.path.join(env.foreman_runs, name)
        if not os.path.isdir(path):  # the .log files beside the runs
            continue
        last = newest_file_time(path)
        proc = running.get(os.path.realpath(path))
        done = os.path.isfile(os.path.join(path, "summary.md"))
        if proc is None and (last is None
                             or now - base.parse_time(last) > RUN_LISTED):
            continue
        run_state = "running" if proc else ("done" if done else "dead")
        row = {"run": name, "state": run_state, "step": "", "pid": None,
               "started": None, "last_activity": last, "duration_s": None,
               "cost_usd": None, "week_before": week_pct(env, path,
                                                         "usage.before"),
               "week_after": week_pct(env, path, "usage.after")}
        if proc:
            row.update(step=proc["step"], pid=proc["pid"],
                       started=proc["started"], model=proc["model"],
                       backend=proc["backend"], parent=proc["parent"])
        elif done:
            first = lanes.read_text(
                os.path.join(path, "summary.md")).split("\n", 1)[0]
            row["step"] = first.removeprefix("# ").strip()
        tokens = os.path.join(path, "tokens.json")
        if os.path.isfile(tokens):
            data = lanes.load_json(tokens, {})
            row["cost_usd"] = data.get("total", {}).get("cost_usd")
            durations = [s["duration_s"] for s in data.get("sessions", [])
                         if "duration_s" in s]
            row["duration_s"] = sum(durations) if durations else None
        runs.append(row)
    return runs


def week_pct(env, run_dir, name):
    path = os.path.join(run_dir, name)
    if not os.path.isfile(path):
        return None
    rows = parse_panels(env, lanes.read_text(path), mtime_of(path))
    for row in rows:
        if row["pool"] == "Claude week":
            return row["used_pct"]
    return None


# ---- Waiting, main, CI, findings -------------------------------------------


def parse_questions(text):
    """The rows of docs/plan/questions.tsv, each a dict by column."""
    lines = text.split("\n")
    if lines[0].split("\t") != QUESTION_COLUMNS:
        raise ValueError("questions.tsv: the header must be %s"
                         % "\t".join(QUESTION_COLUMNS))
    rows = []
    for lineno, line in enumerate(lines[1:], 2):
        if not line.strip():
            continue
        fields = line.split("\t")
        if len(fields) != len(QUESTION_COLUMNS):
            raise ValueError("questions.tsv line %d: %d fields, want %d"
                             % (lineno, len(fields), len(QUESTION_COLUMNS)))
        row = dict(zip(QUESTION_COLUMNS, fields))
        if row["kind"] not in QUESTION_KINDS:
            raise ValueError("questions.tsv line %d: kind %r is not one of %s"
                             % (lineno, row["kind"], sorted(QUESTION_KINDS)))
        rows.append(row)
    return rows


def collect_waiting(env, state):
    """What needs russ: the open rows of questions.tsv, nothing else.

    A branch ahead of main with no worker is the orchestrator's to merge
    (russ reviews nothing by rule, 2026-10-23): it shows under Lanes.
    """
    waiting = []
    try:
        questions = parse_questions(read_plan_file(env, "questions.tsv"))
    except FileNotFoundError as e:
        state["errors"].append("waiting: %s" % e)
        questions = []
    for q in questions:
        if q["status"] == "open":
            waiting.append({
                "kind": q["kind"], "id": q["id"], "text": q["text"],
                "provisional": q["provisional"], "since": q["date"],
                "where": "docs/plan/questions.tsv"})
    return waiting


def collect_followups(env, state):
    """Every open follow-up with its state, and one count of the closed rows.

    A row is open by followups.is_open (the status word is empty or "open");
    every other row counts as closed by its status word and none is listed.
    A row is in flight when a running foreman run names it (followup_names
    against running_foreman_names); in flight wins over fired. Only a fired
    row no run names carries the NOT_DISPATCHED flag, and only when its
    trigger fired more than NOT_DISPATCHED_AFTER_DAYS days ago, measured
    from the day the trigger fired (row_fire_day), not the row's date. When
    the foremen collector failed ("foremen" in state["stale"]) the flag is
    withheld: the running list is the last good scan, so the section cannot
    know that no run is dispatching the row.

    Raises ValueError, naming the lines, for a followups.tsv that
    followups.parse finds malformed: the section keeps its last good value.
    """
    rows, problems = followups.parse(read_plan_file(env, "followups.tsv"))
    if problems:
        raise ValueError("followups.tsv: " + "; ".join(problems))
    tz = lanes.local_timezone(env)
    today = now_of(env).astimezone(tz).date()
    log_lines, merge_days = [], {}
    if followups.wants_subjects(rows):
        log_lines = git(env, env.main_repo,
                        *followups.MAIN_FIRE_ARGS).splitlines()
        merge_days = merge_fire_days(log_lines, tz)
    subjects = followups.subjects_of(log_lines)
    fired_ids = {row["id"] for row in followups.fired(rows, subjects, today)}
    flight = running_foreman_names(state)
    flight_stale = "foremen" in state["stale"]
    open_rows, closed = [], 0
    for row in rows:
        if not followups.is_open(row):
            closed += 1
            continue
        open_rows.append({
            "id": row["id"], "date": row["date"], "owner": row["owner"],
            "trigger": row["trigger"], "what": row["what"],
            "state": followup_state(row, row["id"] in fired_ids, flight,
                                    today, merge_days, flight_stale)})
    return {"fired": [{k: row[k] for k in (
                "id", "date", "owner", "trigger", "what")}
            for row in rows if row["id"] in fired_ids],
            "open": open_rows, "closed": closed}


def merge_fire_days(log_lines, tz):
    """The day each step first landed on main, from log_lines.

    The lines are followups.MAIN_FIRE_ARGS's "%ct %s": the commit's time,
    one space, the subject. The oldest commit naming a step is the merge
    that landed it, so its day is when a merged: trigger waiting on the
    step fired.
    """
    days = {}
    for line in log_lines:
        stamp, _, subject = line.partition(" ")
        step = followups.step_of_subject(subject)
        if not step:
            continue
        day = datetime.datetime.fromtimestamp(int(stamp), tz).date()
        if step not in days or day < days[step]:
            days[step] = day
    return days


def row_fire_day(row, merge_days):
    """The day the row's trigger fired; the row's date when none is recorded.

    A date: trigger fires on the later of its own day and the row's date: a
    row dated after its trigger cannot have been waiting when it fired. A
    merged: trigger fires on the day its step landed (merge_days, from the
    same log lines followups.fired reads, so a fired row's step is there).
    A closed: trigger fires when its target row was closed, which the file
    does not record, so the row's date stands in.
    """
    kind, value = followups.parse_trigger(row["trigger"])
    if kind == "merged":
        return merge_days[value]
    if kind == "date":
        return max(datetime.date.fromisoformat(row["date"]),
                   datetime.date.fromisoformat(value))
    return datetime.date.fromisoformat(row["date"])


def followup_names(row):
    """The names a running run's step or parent can share with the row.

    The row's id, and for a merged: trigger the step it waits on
    (followups.parse_trigger); a date: or closed: trigger names no step.
    """
    names = {row["id"]}
    kind, value = followups.parse_trigger(row["trigger"])
    if kind == "merged":
        names.add(value)
    return names


def running_foreman_names(state):
    """The steps and parents of the foreman runs /proc shows running.

    collect_foremen has already scanned /proc (COLLECTORS runs it first);
    --parent is the delegating step foreman.py records for the run.
    """
    return {name
            for run in state.get("foremen", []) if run["state"] == "running"
            for name in (run.get("step"), run.get("parent")) if name}


def followup_state(row, fired, flight, today, merge_days, flight_stale):
    """fired, in flight or waiting; NOT_DISPATCHED when the firing went stale.

    The staleness counts whole days from the day the trigger fired
    (row_fire_day), not from the row's date: a row written before its step
    merged must not flag on the merge's own day (russ, 2026-10-24), and a
    fire day after today counts as today. With flight_stale (the foremen
    collector failed; the running list is the last good scan) the flag is
    withheld: the section cannot know that no run is dispatching the row.
    """
    if followup_names(row) & flight:
        return "in flight"
    if fired:
        age = max(0, (today - row_fire_day(row, merge_days)).days)
        if not flight_stale and age > NOT_DISPATCHED_AFTER_DAYS:
            return NOT_DISPATCHED
        return "fired"
    return "waiting"


def wake_for_followups(env, state):
    """Wakes the orchestrator once for the fired rows it was not told of.

    The wake script is run in the foreground and waited for, up to
    WAKE_TIMEOUT. Each row is attempted once (followups.wake_new records it
    first): a failure, a timeout included, is one error line and is not
    repeated by a later refresh. A section kept from an earlier refresh is
    not acted on.
    """
    if "followups" in state["stale"]:
        return

    def run_wake(argv):
        return env.wake_run(argv, WAKE_TIMEOUT)

    error = followups.wake_new(
        state["followups"]["fired"], env.followups_attempted, env.wake_script,
        run_wake)
    if error is not None:
        state["errors"].append("followups: " + error)


def collect_main(env, state):
    ahead = git(env, env.main_repo, "rev-list", "--count", "origin/main..main")
    return {"ahead_of_origin": int(ahead)}


def collect_ci(env, state):
    path = env.path("ci.json")
    if not os.path.isfile(path):
        return {"read_at": None, "runs": []}
    return {"read_at": base.fmt(mtime_of(path)),
            "runs": lanes.load_json(path, [])}


def collect_liveness(env, state):
    """The last scheduled liveness check, as liveness.json on disk.

    A missing file is an error, not an empty reading: the first check has not
    run yet, and the panel must say so rather than look healthy.
    """
    path = env.path("liveness.json")
    if not os.path.isfile(path):
        raise CollectorError("no liveness check has written liveness.json yet")
    try:
        doc = json.loads(lanes.read_text(path))
    except ValueError as e:
        raise CollectorError("liveness.json is not valid JSON: %s" % e)
    if not isinstance(doc, dict):
        raise CollectorError("liveness.json is not an object")
    try:
        base.parse_time(doc["checked_at"])
    except (KeyError, TypeError, ValueError):
        raise CollectorError("liveness.json has no valid checked_at")
    for foreman in doc.get("foremen", []):
        if foreman.get("state") not in FOREMAN_STATES:
            raise CollectorError("foreman %s has unknown state %r"
                                 % (foreman.get("name"), foreman.get("state")))
    for pool in doc.get("pools", []):
        if pool.get("plan") not in POOL_PLANS:
            raise CollectorError("pool %s has unknown plan %r"
                                 % (pool.get("name"), pool.get("plan")))
    return doc


# The reviewer column names a model in many spellings (Sonnet, sonnet,
# claude-sonnet-5-5, dcfs-style-reviewer/sonnet/high); the family is what a
# model-fit question needs. Order matters only for the first that occurs.
REVIEWER_FAMILIES = [("haiku", "haiku"), ("sonnet", "sonnet"),
                     ("opus", "opus"), ("argon", "argon"),
                     ("flash", "gemini-flash")]


def reviewer_model(field):
    text = field.lower()
    for word, family in REVIEWER_FAMILIES:
        if word in text:
            return family
    return base.NO_MODEL


def open_findings(rows):
    return [r for r in rows if base.outcome_kind(r["outcome"]) == "open"
            and r["severity"] != "none"]


def collect_findings(env, state):
    by_severity = {}
    by_step = {}
    for row in open_findings(base.parse_findings(
            read_plan_file(env, "review-findings.tsv"))):
        severity = row["severity"]
        by_severity[severity] = by_severity.get(severity, 0) + 1
        steps = by_step.setdefault(row["step"], {})
        steps[severity] = steps.get(severity, 0) + 1
    return {"open": sum(by_severity.values()), "by_severity": by_severity,
            "by_step": by_step}


FIT_SOURCES = ["docs/plan/review-findings.tsv"]
# (heading of the table's section, the file under docs/plan as path parts or
# None for the draft in the user's cache, whether it is a draft)
TRIALS = [
    ("Summary", ("notes", "model-trial-2026-10-21", "t1-scores.md"), False),
    ("Per-model totals", None, True),
]


def markdown_table(text, heading):
    """(header cells, rows of cells) of the first table under `## heading`."""
    lines = base.section(text, heading)
    if lines is None:
        return None
    table = []
    for line in lines:
        if line.startswith("|"):
            table.append(
                [c.strip() for c in line.strip().strip("|").split("|")])
        elif table:
            break
    table = [row for row in table if not set("".join(row)) <= set("-: ")]
    return (table[0], table[1:]) if table else None


def shown_path(path, home):
    """The path with the home directory written as ~."""
    return "~" + path[len(home):] if path.startswith(home + os.sep) else path


def collect_trials(env, notes):
    trials = []
    for heading, parts, draft in TRIALS:
        path = env.plan_path(*parts) if parts else env.trial_draft
        shown = ("docs/plan/" + "/".join(parts) if parts
                 else shown_path(path, env_home(env)))
        if not os.path.isfile(path):
            continue
        text = lanes.read_text(path)
        table = markdown_table(text, heading)
        if table is None:
            notes.append("%s: no table under '## %s'" % (shown, heading))
            continue
        title = text.split("\n", 1)[0].removeprefix("# ").strip()
        trials.append({"title": title or shown, "source": shown,
                       "draft": draft, "header": table[0], "rows": table[1]})
    return trials


def collect_fit(env, state):
    """Per reviewer model: what it raised, and what became of it."""
    models = {}
    for row in base.parse_findings(read_plan_file(env, "review-findings.tsv")):
        if row["severity"] == "none":
            continue
        m = models.setdefault(reviewer_model(row["reviewer"]), {
            "raised": {}, "total": 0, "fixed": 0, "rejected": 0,
            "decided": 0, "open": 0})
        m["raised"][row["severity"]] = m["raised"].get(row["severity"], 0) + 1
        m["total"] += 1
        m[base.outcome_kind(row["outcome"])] += 1
    notes = []
    return {
        "sources": FIT_SOURCES + [
            "docs/plan/" + "/".join(parts) if parts
            else shown_path(env.trial_draft, env_home(env))
            for _, parts, _ in TRIALS],
        "models": [dict(model=name, **m) for name, m in sorted(
            models.items(), key=lambda kv: (-kv[1]["total"], kv[0]))],
        "trials": collect_trials(env, notes), "notes": notes}


# ---- Servers, ledger, chains, cost -----------------------------------------


def collect_servers(env, state):
    """Whether each server is busy, and for how long, by OpenCode sessions.

    Busy means a session on the server's provider that has no `outcome` and
    was updated within SESSION_SILENT. The page of sessions is the newest by
    update, so a busy session is on it; a server it never mentions has been
    idle longer than the page reaches.
    """
    if "opencode" in state["stale"]:
        raise CollectorError("the OpenCode sessions could not be read")
    now = now_of(env)
    rows = []
    for name in config_or_defaults(env)["servers"]:
        mine = [s for s in state["opencode"] if s["provider"] == name]
        flying = [s for s in mine if s["open"]
                  and now - base.parse_time(s["updated"]) <= SESSION_SILENT]
        if flying:
            since = min(s["created"] for s in flying)
        else:
            since = max((s["updated"] for s in mine), default=None)
        rows.append({
            "name": name, "busy": bool(flying), "since": since,
            "sessions_in_flight": len(flying),
            "stale_open": sum(1 for s in mine if s["open"]) - len(flying),
            "read_at": base.fmt(now)})
    return rows


def model_matches(requested, ran):
    """Whether the model that ran answers the request (haiku, claude-...)."""
    a, b = base.model_name(requested), base.model_name(ran)
    return a == b or a in b or b in a


REQUESTED = re.compile(r"(?:^|[;\s])requested=([^;\s]+)")


def read_ledger(env):
    path = env.ledger_path()
    try:
        text = lanes.read_text(path)
    except OSError as e:
        raise base.ledger_error(e, path) from None
    return base.parse_ledger(text)


def collect_ledger(env, state):
    now = now_of(env)
    rows = read_ledger(env)
    anomalies = []
    for row in rows:
        found = REQUESTED.search(row["notes"])
        if found and row["model"] and not model_matches(found.group(1),
                                                        row["model"]):
            anomalies.append({
                "id": row["id"], "step": row["step"], "kind": "model",
                "text": "asked for %s, ran %s" % (found.group(1),
                                                  row["model"])})
        if (row["verdict"] == "running" and row["dispatched"]
                and now - base.parse_time(row["dispatched"])
                > LEDGER_RUNNING_MAX):
            anomalies.append({
                "id": row["id"], "step": row["step"], "kind": "stale",
                "text": "running since %s" % row["dispatched"]})
    return {"rows": len(rows), "anomalies": anomalies}


def collect_chains(env, state):
    """Each role's lead model, the first that is available, and a warning."""
    chains = model_chain.load_chains(env.chains)
    avail = model_chain.Availability(env.availability)
    now = now_of(env)
    pools = {p["provider"]: p for p in state["pools"] if p.get("provider")}
    rows = []
    for role in model_chain.ROLES:
        chain = chains.roles.get(role)
        if chain is None:
            continue
        first = chain.models[0]
        deciding = role in model_chain.DECIDING_ROLES
        usable = next((m for m in chain.models
                       if avail.blocking(m, now, deciding) is None
                       and base.stopped_pool(pools, m) is None), None)
        warnings = []
        blocked = avail.blocking(first, now, deciding)
        if blocked is not None:
            warnings.append("%s is exhausted: %s" % (
                first, model_chain.describe_mark(*blocked)))
        elif base.stopped_pool(pools, first) is not None:
            pool = base.stopped_pool(pools, first)
            warnings.append("leads with %s, whose pool %s is %s" % (
                first, pool["name"], pool["status"]))
        if usable is None:
            warnings.append("every model in the chain is exhausted")
        rows.append({"role": role, "first": first, "first_available": usable,
                     "warning": "; ".join(warnings)})
    return rows


NO_WEEK = {"per_step": None, "steps": 0, "windows": []}
COST_SOURCES = [base.LEDGER_SOURCE,
                "~/.cache/dcfs/foreman-runs/*/tokens.json", base.WEEK_SOURCE]


def run_costs(env, notes):
    """{step: [(model, role, cost or None)]} from the foreman runs' sessions."""
    costs = {}
    if not os.path.isdir(env.foreman_runs):
        return costs
    for name in sorted(os.listdir(env.foreman_runs)):
        path = os.path.join(env.foreman_runs, name, "tokens.json")
        if not os.path.isfile(path):
            continue
        try:
            sessions = lanes.load_json(path, {})["sessions"]
            found = [(base.model_name(s["model"]), s["role"], s.get("cost_usd"))
                     for s in sessions]
        except COLLECT_ERRORS as e:
            notes.append("%s: %s" % (path, e))
            continue
        if base.base_step(name):
            costs.setdefault(base.base_step(name), []).extend(found)
    return costs


WEEK_NOTES = [
    "% of week: each Claude week's meter peak shared among the tokens the "
    "ledger logged in it, cache reads included; the meter reads whole "
    "percents",
    "the ledger has the orchestrator's own sessions only from the Stop hook "
    "that logs them, so earlier weeks have none; the meter also moves for "
    "sessions the ledger lacks, so each step's figure includes a share of "
    "them",
]
SHARE_NOTES = WEEK_NOTES + [
    "readings of the agy pools come from the panels foreman saved and the "
    "dashboard's history, which keeps one week, and Go's from that history "
    "alone: an older week of theirs has no reading and is unmeasured",
    "OpenCode Go: ledger rows carry no cost, so its week is shared by "
    "tokens, across models of different price",
]
# A chosen display bound with no outside source: the newest eight weeks, about
# two months, fit a screen beside the other panels.
SHARE_WEEKS_SHOWN = 8


def week_readings(env, state, notes):
    """{pool: (reset time, readings)} for each pool of quota_share.POOLS.

    The readings are the {"when", "actual"} of its meter. The Claude week's
    are budget.json's: dashboard_lanes.py quota keeps every reading of the
    week there and refuses a falling one, so the panels of foreman and
    quota.json add only unvetted copies. The other pools' are the panels
    foreman saved, quota.json and the history of pools. A pool's reset time
    is the newest one any of them gives, or None.
    """
    env = dataclasses.replace(env, read_meters=False)
    seen = {pool: [] for pool in quota_share.POOLS}
    try:
        for read, _, rows in meter_candidates(env, state):
            for row in rows:
                if row.get("pool") in seen:
                    seen[row["pool"]].append(
                        (read, row["resets"], row["used_pct"]))
    except COLLECT_ERRORS as e:
        notes.append("the meter readings of foreman's panels and quota.json "
                     "could not be read: %s" % e)
    try:
        for h in lanes.load_json(env.path("pools_history.json"), []):
            if h["pool"] in seen:
                seen[h["pool"]].append(
                    (base.parse_time(h["when"]), h["resets"], h["used_pct"]))
    except COLLECT_ERRORS as e:
        notes.append("%s: %s" % (base.POOLS_HISTORY_SOURCE, e))
    budget = []
    try:
        budget = lanes.load_json(env.path("budget.json"), [])
    except COLLECT_ERRORS as e:
        notes.append("%s: %s" % (base.WEEK_SOURCE, e))
    out = {}
    for pool, found in seen.items():
        found.sort(key=lambda f: f[0])
        resets = next((f[1] for f in reversed(found) if f[1]), None)
        readings = budget if pool == quota_share.CLAUDE_WEEK else [
            {"when": base.fmt(f[0]), "actual": f[2]} for f in found]
        out[pool] = (resets, readings)
    return out


def pool_rows(rows, pool):
    """[(step, tokens, dispatched)] of the ledger rows that draw `pool`.

    A step's rows are its own and those that name it as `parent=` (foreman's
    delegated work).
    """
    return [(base.ledger_step(row), base.as_int(row["tokens"]),
             row["dispatched"])
            for row in rows if quota_share.pool_of(row) == pool]


def convert_pool(rows, pool, readings, notes):
    """quota_share.convert for the ledger rows of one pool."""
    resets, found = readings[pool]
    placed = pool_rows(rows, pool)
    if resets is None and placed:
        notes.append("no reset time for the %s is known, so no step's share "
                     "of it is computed" % pool)
    return quota_share.convert(placed, resets, found)


def week_spend(env, state, rows, notes):
    """(per step, per week) shares of the Claude plan's weekly meter."""
    readings = week_readings(env, state, notes)
    steps, windows = convert_pool(rows, quota_share.CLAUDE_WEEK, readings,
                                  notes)
    return steps, [{k: v for k, v in w.items() if k != "index"}
                   for w in windows]


def collect_cost(env, state):
    """Cost and review rounds of each merged step, grouped by model and role.

    Cost is only known for foreman runs (tokens.json); a subagent's ledger
    row has tokens. A foreman run's own ledger row repeats its tokens.json,
    so it is not counted again. The share of the Claude week is summed from
    every row of the step instead (week_spend).
    """
    notes = []
    spend, windows = week_spend(env, state, read_ledger(env), notes)
    by_step, merged = base.merged_order(read_ledger(env))
    runs = run_costs(env, notes)
    steps = []
    groups = {}
    for step in merged:
        recorded = [base.as_int(r["rounds"]) for r in by_step[step]
                    if base.as_int(r["rounds"]) is not None]
        rounds = sum(recorded) if recorded else None
        used = {}
        for model, role, cost in runs.get(step, []):
            used.setdefault((model, role), {"cost": [], "tokens": None})[
                "cost"].append(cost)
        for r in by_step[step]:
            if r["notes"].startswith("foreman"):
                continue
            entry = used.setdefault((base.model_name(r["model"]), r["agent"]),
                                    {"cost": [], "tokens": None})
            entry["tokens"] = (entry["tokens"] or 0) + (
                base.as_int(r["tokens"]) or 0)
        known = [c for e in used.values() for c in e["cost"]
                 if c is not None]
        share = spend.get(step, {"pct": None, "unconverted": 0})
        steps.append({
            "step": step, "rounds": rounds,
            "cost_usd": sum(known) if known else None,
            "week_pct": share["pct"], "week_unconverted": share["unconverted"],
            "models": sorted("%s/%s" % key for key in used)})
        for key, entry in used.items():
            g = groups.setdefault(key, {"steps": 0, "costs": [],
                                        "rounds": [], "tokens": None})
            g["steps"] += 1
            if rounds is not None:
                g["rounds"].append(rounds)
            costs = [c for c in entry["cost"] if c is not None]
            if costs:
                g["costs"].append(sum(costs))
            if entry["tokens"] is not None:
                g["tokens"] = (g["tokens"] or 0) + entry["tokens"]
    rows = []
    for (model, role), g in groups.items():
        cost = sum(g["costs"]) if g["costs"] else None
        rows.append({
            "model": model, "role": role, "steps": g["steps"],
            "cost_usd": cost,
            "cost_per_step": cost / len(g["costs"]) if g["costs"] else None,
            "rounds_per_step": (sum(g["rounds"]) / len(g["rounds"])
                                if g["rounds"] else None),
            "tokens": g["tokens"]})
    rows.sort(key=lambda r: (-(r["cost_usd"] or 0), r["model"], r["role"]))
    shares = [st["week_pct"] for st in steps if st["week_pct"] is not None]
    week = {"per_step": sum(shares) / len(shares) if shares else None,
            "steps": len(shares), "windows": windows}
    return {"sources": COST_SOURCES,
            "steps": list(reversed(steps))[:COST_STEPS_SHOWN],
            "groups": rows, "week": week, "notes": notes + WEEK_NOTES}


def share_data(env, state, rows, notes, landed=()):
    """Every merged step's percent of each pool's week, and the weekly chart.

    {"pools": [{"pool", "weeks"}], "steps": [{"step", "pools"}]}, the steps
    oldest first. A step's entry for a pool is absent if none of its rows
    drew the pool; present with "pct" None if none of them could be
    converted (quota_share.convert says why). A week's merged steps are the
    ones whose newest row in the pool was dispatched in it. `landed` names
    steps that reached main whatever their rows say; the ledger's verdict
    is bookkeeping and can lag, so they follow the steps it marks merged.
    """
    readings = week_readings(env, state, notes)
    by_step, merged = base.merged_order(rows)
    merged += sorted((s for s in landed
                      if s in by_step and s not in merged), key=base.step_key)
    converted = {}
    pools = []
    for pool in quota_share.POOLS:
        steps, windows = convert_pool(rows, pool, readings, notes)
        converted[pool] = steps
        weeks = quota_share.weekly(steps, windows, merged)
        pools.append({"pool": pool, "weeks": weeks})
    steps = [{"step": step, "pools": {
        pool: {"pct": converted[pool][step]["pct"],
               "unconverted": converted[pool][step]["unconverted"]}
        for pool in quota_share.POOLS if step in converted[pool]}}
        for step in merged]
    return {"pools": pools, "steps": steps}


def collect_share(env, state):
    """What each merged step spent of every pool's weekly quota.

    The Claude figures are the cost panel's (the same quota_share.convert
    over the same readings); the agy pools and Go are converted the same
    way. The newest steps and weeks are kept for the page.
    """
    notes = []
    data = share_data(env, state, read_ledger(env), notes)
    for pool in data["pools"]:
        pool["weeks"] = [{k: v for k, v in w.items() if k != "index"}
                         for w in pool["weeks"][-SHARE_WEEKS_SHOWN:]]
    return {"sources": base.SHARE_SOURCES,
            "pools": data["pools"],
            "steps": list(reversed(data["steps"]))[:COST_STEPS_SHOWN],
            "notes": notes + SHARE_NOTES}


# ---- Product: plan, README -------------------------------------------------

STEP_HEADING = re.compile(r"^## (\d+\.\d+[a-z]?)(?=\s|$)")
LEAD_IN = re.compile(r"^then in this order:\s*")
DONE_IN_PARENS = re.compile(r"\([^)]*\bdone\b")
MERGED_IN_PARENS = re.compile(r"\([^)]*\bmerged\b")


def plan_headings(phases_dir):
    """{step id: heading text} for the `## N.M` headings of the phase files."""
    headings = {}
    if not os.path.isdir(phases_dir):
        return headings
    for name in sorted(os.listdir(phases_dir)):
        if not name.endswith(".md"):
            continue
        for line in lanes.read_text(os.path.join(phases_dir, name)
                                    ).splitlines():
            match = STEP_HEADING.match(line)
            if match:
                headings.setdefault(match.group(1), line[3:])
    return headings


def heading_for(step, headings):
    """The heading of `step` or of its parent: 25.94a falls back to 25.94."""
    match = base.STEP_ID.match(step)
    if not match:
        return ""
    step_id = match.group(0)
    return headings.get(step_id) or (
        headings.get(step_id[:-1]) if step_id[-1].isalpha() else "") or ""


NO_ENTRY = "(no plan entry)"
ELLIPSIS = "\u2026"
LEADING_ID = re.compile(r"^\d+\.\d+[a-z]?\s*")


def heading_title(heading):
    """The heading without its number and its trailing (attribution, status)."""
    text = LEADING_ID.sub("", heading).strip()
    if text.endswith(")"):
        depth = 0
        for i in range(len(text) - 1, -1, -1):
            if text[i] == ")":
                depth += 1
            elif text[i] == "(":
                depth -= 1
                if depth == 0:
                    return text[:i].rstrip() or text
    return text


def cut_title(text, width=TITLE_WIDTH):
    """`text` in at most `width` characters: cut at a word, ending in ..."""
    if len(text) <= width:
        return text
    room = width - 1
    if text[room] == " ":
        head = text[:room]
    else:
        head = text[:room].rpartition(" ")[0] or text[:room]
    return head.rstrip(" ,;:-") + ELLIPSIS


def step_label(titles, ref):
    """(label, full heading) of a step: "25.73a Lane setup", the heading.

    A slice (25.73a, 25.83 S2) takes its parent's title and keeps its own
    name. What is not a step (main, detached) comes back as it is.
    """
    if not base.STEP_REF.fullmatch(ref):
        return ref, ""
    heading = heading_for(ref, titles)
    if not heading:
        return "%s %s" % (ref, NO_ENTRY), ""
    return "%s %s" % (ref, cut_title(heading_title(heading))), heading


def split_top_level(text, separator):
    parts = []
    depth = 0
    current = []
    for char in text:
        if char == "(":
            depth += 1
        elif char == ")":
            depth = max(0, depth - 1)
        if char == separator and depth == 0:
            parts.append("".join(current))
            current = []
        else:
            current.append(char)
    parts.append("".join(current))
    return [p.strip() for p in parts if p.strip()]


def parse_milestones(text):
    """The README's milestone table: steps marked done against steps listed.

    {"rows": [{id, name, entries: [{text, done}], done, total, gate}],
     "notes": [...]}. The Steps cell is free text, so the count has rules
    (see the first note): they are stated in the notes, not guessed past.
    """
    lines = base.section(text, "Milestones")
    if lines is None:
        return {"rows": [], "notes": ["the README has no Milestones section"]}
    rows = []
    notes = ["counted by comma-separated entry: an entry is done when its "
             "parentheses say done; a range or an 'and' group is one entry"]
    merged_open = 0
    for line in lines:
        if not line.startswith("|"):
            continue
        cells = [c.strip() for c in line.strip().strip("|").split("|")]
        if not cells[0] or set(cells[0]) <= set("-"):
            continue
        if len(cells) != 4:
            notes.append("milestone row %s has %d cells, not 4: skipped"
                         % (cells[0], len(cells)))
            continue
        entries = []
        for item in split_top_level(cells[2], ","):
            item = LEAD_IN.sub("", item)
            done = bool(DONE_IN_PARENS.search(item))
            if not done and MERGED_IN_PARENS.search(item):
                merged_open += 1
            entries.append({"text": item, "done": done})
        rows.append({
            "id": cells[0], "name": cells[1], "entries": entries,
            "done": sum(e["done"] for e in entries), "total": len(entries),
            "gate": cells[3]})
    if merged_open:
        notes.append("%d entries say merged but not done: counted as open"
                     % merged_open)
    return {"rows": rows, "notes": notes}


def collect_milestones(env, state):
    return parse_milestones(read_plan_file(env, "README.md"))


def collect_next(env, state):
    text = read_plan_file(env, "README.md")
    milestones = parse_milestones(text)
    queue = base.parse_queue(text)
    current = next((r for r in milestones["rows"] if r["done"] < r["total"]),
                   None)
    entries = [e["text"] for e in current["entries"] if not e["done"]
               ] if current else []
    return {
        "milestone": current["id"] if current else None,
        "entries": entries[:NEXT_SHOWN],
        "queue": [i for i in queue["items"] if i["state"] != "done"
                  ][:NEXT_SHOWN],
        "notes": queue["notes"],
    }


def collect_titles(env, state):
    """{step id: plan heading} from main's plan and the lanes' own plans.

    A step's entry is written on its own branch, so the lane's copy counts.
    """
    titles = plan_headings(env.plan_path("phases"))
    for lane in state.get("lanes", []):
        if lane["state"] != "idle":
            titles.update(plan_headings(os.path.join(
                lane["path"], "docs", "plan", "phases")))
    return titles


def collect_working(env, state):
    main_headings = plan_headings(env.plan_path("phases"))
    working = []
    for lane in state.get("lanes", []):
        if lane["state"] == "idle":
            continue
        own = plan_headings(os.path.join(lane["path"], "docs", "plan",
                                         "phases"))
        working.append({
            "lane": lane["lane"], "step": lane["step"],
            "heading": heading_for(lane["step"], own)
            or heading_for(lane["step"], main_headings),
            "state": lane["state"], "ahead": lane["ahead"],
            "workers": [worker_label(w) for w in lane["workers"]],
        })
    return working


def worker_label(worker):
    if worker["kind"] == "foreman":
        return "foreman %s/%s" % (worker["backend"], worker["model"])
    if worker["kind"] == "agy":
        return "agy %s" % worker["model"]
    return "opencode %s/%s" % (worker["provider"], worker["model"])


STEP_OF_SUBJECT = re.compile(r"^(\d+\.\d+[^\s:]*):")
AREA_OF_SUBJECT = re.compile(r"^([a-z][\w-]*):")


def collect_landed(env, state):
    since = now_of(env) - datetime.timedelta(days=LANDED_DAYS)
    out = git(env, env.main_repo, "log", "--first-parent", "main",
              "--since=" + base.fmt(since), "--format=%h%x09%cI%x09%s")
    groups = {}
    bookkeeping = {}
    for line in out.splitlines():
        commit, date, subject = line.split("\t", 2)
        match = STEP_OF_SUBJECT.match(subject)
        if match is None:
            # main's history is mostly direct plan: commits; they are not
            # steps landing, so they are counted, not listed.
            area = AREA_OF_SUBJECT.match(subject)
            name = area.group(1) if area else "other"
            bookkeeping[name] = bookkeeping.get(name, 0) + 1
            continue
        group = groups.setdefault(
            match.group(1),
            {"step": match.group(1), "newest": date, "commits": []})
        group["commits"].append(
            {"hash": commit, "date": date, "subject": subject})
    return {"since": base.fmt(since), "groups": list(groups.values()),
            "bookkeeping": bookkeeping}


EMPTY_PLAN = {"sources": [], "pools": [], "facts": {}, "picks": [],
              "notes": [], "free_pools": [],
              "forecast": {"queue_steps": None, "merge_rate": None}}


def collect_plan(env, state):
    """Each weekly pool's reserve and forecast, how busy the free pools were,
    and each role's pick.

    cost_data.plan makes it from the pools this refresh has read, the ledger,
    the meters and the plan's Queue. The steps that landed on main in the
    last week are the commits of the `landed` section, so the refresh does not
    read the whole of git.
    """
    notes = []
    now = now_of(env)
    ledger = read_ledger(env)
    runs = cost_data.load_runs(env.foreman_runs, notes)
    readings = week_readings(env, state, notes)
    landed = {g["step"] for g in state.get("landed", {}).get("groups", [])
              if base.base_step(g["step"]) == g["step"]}
    merged = set(base.merged_order(ledger)[1]) | landed
    path = env.plan_path("README.md")
    try:
        text = lanes.read_text(path)
    except OSError:
        text = None
    queue, rate, drawn, notes, role_costs = cost_data.demand(
        ledger, runs, readings, merged, now, pool_price.DEFAULT_WINDOW_DAYS,
        (path, text), notes)
    try:
        chains, avail = cost_data.load_chains(env.chains, env.availability)
    except model_chain.ChainError as e:
        chains = avail = None
        notes.append("%s; no role's pick is shown" % e)
    jobs = cost_data.recent_jobs(ledger, runs, readings, now,
                                 pool_price.DEFAULT_WINDOW_DAYS, notes)
    return cost_data.plan(state["pools"], now, readings, queue, rate, drawn,
                          chains, avail, notes, role_costs, jobs=jobs,
                          busy=cost_data.free_pool_busy(ledger, now))


# ---- refresh ---------------------------------------------------------------

# Order matters: later collectors read the sections of earlier ones.
COLLECTORS = [
    ('openrouter', collect_openrouter, {}),
    ("opencode", collect_opencode, []),
    ("pools", collect_pools, []),
    ("servers", collect_servers, []),
    ("lanes", collect_lanes, []),
    ("foremen", collect_foremen, []),
    ("waiting", collect_waiting, []),
    ("followups", collect_followups, EMPTY_FOLLOWUPS),
    ("main", collect_main, {}),
    ("liveness", collect_liveness, EMPTY_LIVENESS),
    ("ci", collect_ci, {"read_at": None, "runs": []}),
    ("findings", collect_findings,
     {"open": 0, "by_severity": {}, "by_step": {}}),
    ("ledger", collect_ledger, {"rows": 0, "anomalies": []}),
    ("chains", collect_chains, []),
    ("fit", collect_fit,
     {"sources": [], "models": [], "trials": [], "notes": []}),
    ("cost", collect_cost,
     {"sources": [], "steps": [], "groups": [], "week": NO_WEEK,
      "notes": []}),
    ("share", collect_share,
     {"sources": [], "pools": [], "steps": [], "notes": []}),
    ("titles", collect_titles, {}),
    ("working", collect_working, []),
    ("landed", collect_landed,
     {"since": None, "groups": [], "bookkeeping": {}}),
    ("plan", collect_plan, EMPTY_PLAN),
    ("milestones", collect_milestones, {"rows": [], "notes": []}),
    ("next", collect_next,
     {"milestone": None, "entries": [], "queue": [], "notes": []}),
]


def refresh(env, read_meters=False):
    """Collects every section, writes state.json and returns the state.

    A collector that fails keeps the section's previous value, named in
    `stale`, and adds one line to `errors`; nothing is retried. A tool that
    was not found is one line, however many sections ran it.
    """
    env = dataclasses.replace(env, read_meters=read_meters,
                              tools=config_or_defaults(env)["tools"],
                              missing={})
    state = {"generated": env.current_time(), "errors": [], "stale": []}
    try:
        previous = lanes.load_json(env.path("state.json"), {})
    except ValueError as e:
        previous = {}
        state["errors"].append("state: previous state.json unreadable: %s"
                               % e)
    for name, collector, empty in COLLECTORS:
        try:
            state[name] = collector(env, state)
        except COLLECT_ERRORS as e:
            add_error(state, name, e)
            state["stale"].append(name)
            state[name] = previous.get(name, copy.deepcopy(empty))
    wake_for_followups(env, state)
    state["errors"] += ["tools: %s" % m for m in env.missing.values()]
    lanes.write_atomic(env.path("state.json"),
                       json.dumps(state, indent=2) + "\n")
    return state


# ---- show ------------------------------------------------------------------


def local(iso_time, tz):
    if not iso_time:
        return "-"
    when = base.parse_time(iso_time).astimezone(tz)
    return "%s %s" % (when.strftime("%a %m-%d %H:%M"), when.tzname())


def ago(iso_time, now):
    seconds = (now - base.parse_time(iso_time)).total_seconds()
    if seconds < 90:
        return "just now"
    if seconds < 90 * 60:
        return "%d min ago" % round(seconds / 60)
    if seconds < 48 * 3600:
        return "%d h ago" % round(seconds / 3600)
    return "%d d ago" % round(seconds / 86400)


def age(iso_time, now):
    return "read " + ago(iso_time, now) if iso_time else "never read"


def bar(used, elapsed, width=20):
    """Used as #, the rest as -, and a | where the window's time has got to."""
    cells = ["-"] * width
    for i in range(min(width, round((used or 0) / 100 * width))):
        cells[i] = "#"
    if elapsed is not None:
        cells[min(width - 1, int(elapsed / 100 * width))] = "|"
    return "[" + "".join(cells) + "]"


def stale_mark(state, name):
    return "  [stale: the last good reading]" if name in state.get(
        "stale", []) else ""


def pool_lines(state, now, tz, credit=False):
    lines = []
    for p in state.get("pools", []):
        if (p["kind"] == "credit") != credit:
            continue
        used = p.get("used_pct")
        parts = ["%-26s %-8s %-13s" % (p["name"], p["kind"], p["status"])]
        if used is not None:
            parts.append("%s %3d%%" % (
                bar(used, base.elapsed_pct(p, now)), used))
        if p.get("used_usd") is not None:
            parts.append("$%.2f of $%g" % (p["used_usd"], p["ceiling_usd"]))
        if p.get("balance_usd") is not None:
            parts.append("balance $%.2f" % p["balance_usd"])
        if p.get("projected") is not None:
            parts.append("-> %.0f%%" % p["projected"])
        if p.get("need_per_day") is not None and p["status"] in (
                "under", "on track"):
            parts.append("needs %.1f/day" % p["need_per_day"])
        if p.get("resets"):
            parts.append("resets %s" % local(p["resets"], tz))
        if p.get("read_at"):
            parts.append(age(p["read_at"], now))
        lines.append("  " + "  ".join(parts))
        if p.get("note"):
            lines.append("      " + p["note"])
        if p.get("dry_at"):
            lines.append("      runs dry %s" % local(p["dry_at"], tz))
        if p.get("spare") is not None:
            lines.append("      %.0f points to place before the reset"
                         % p["spare"])
    return lines or ["  (none)"]


def step_text(state, ref):
    """A step's number and title, for the text view."""
    return step_label(state.get("titles", {}), ref)[0]


def ahead_unknown(lane):
    reason = lane.get("ahead_error")
    return "ahead ? (%s)" % reason if reason else "ahead ?"


def lane_lines(state, now):
    lines = []
    for lane in state.get("lanes", []):
        bits = ["%-7s %-29s %s" % (lane["lane"], lane["state"],
                                   step_text(state, lane["step"]))]
        if lane.get("ahead"):
            bits.append("+%d" % lane["ahead"])
        elif lane.get("ahead") is None and lane["state"] != "idle":
            bits.append(ahead_unknown(lane))
        if lane.get("dirty"):
            bits.append("dirty")
        lines.append("  " + " ".join(bits))
        for w in lane.get("workers", []):
            lines.append("      " + worker_line(w, now))
    return lines or ["  (none)"]


def worker_line(w, now):
    if w["kind"] == "foreman":
        text = "foreman %s %s/%s %s pid %d" % (
            w["mode"], w["backend"], w["model"], w["effort"], w["pid"])
        if w.get("started"):
            text += ", running %s" % duration(
                now - base.parse_time(w["started"]))
        if w.get("last_activity"):
            text += ", active %s" % ago(w["last_activity"], now)
        return text
    if w["kind"] == "agy":
        return "%s %s %s" % (w["label"], w["model"], w["effort"])
    return "opencode %s %s/%s, updated %s" % (
        w["agent"], w["provider"], w["model"], ago(w["updated"], now))


def duration(delta):
    minutes = int(delta.total_seconds() // 60)
    if minutes >= 60:
        return "%dh%02dm" % divmod(minutes, 60)
    return "%d min" % minutes


def foreman_lines(state, now):
    lines = []
    for r in state.get("foremen", []):
        bits = ["%-18s %-8s" % (r["run"], r["state"])]
        if r.get("step"):
            bits.append("step %s" % step_text(state, r["step"]))
        if r.get("cost_usd") is not None:
            bits.append("$%.2f" % r["cost_usd"])
        if r.get("duration_s") is not None:
            bits.append("%.0f min" % (r["duration_s"] / 60))
        if r.get("week_before") is not None and r.get("week_after") is not None:
            bits.append("Claude week %d%% -> %d%%"
                        % (r["week_before"], r["week_after"]))
        if r.get("last_activity"):
            bits.append("active " + ago(r["last_activity"], now))
        lines.append("  " + "  ".join(bits))
    return lines or ["  (none in the last day)"]


def render_text(state, tz):
    """Both views of a state, for a terminal."""
    now = base.parse_time(state["generated"])
    out = ["Mission Control  generated %s" % local(state["generated"], tz)]
    for e in state.get("errors", []):
        out.append("  ! %s" % e)
    out += ["", "== OPS ==", "",
            "Open follow-ups" + stale_mark(state, "followups")]
    out += followup_lines(state, now.astimezone(tz).date())
    out += ["", "Pools on track" + stale_mark(state, "pools")]
    out += pool_lines(state, now, tz)
    out += ["", "Waiting on russ" + stale_mark(state, "waiting")]
    out += ["  %s %s: %s%s" % (
        w["kind"], w["id"], w["text"],
        " (provisional: %s)" % w["provisional"] if w["provisional"] else "")
        for w in state.get("waiting", [])] or ["  (nothing)"]
    out += ["", "Lanes" + stale_mark(state, "lanes")]
    out += lane_lines(state, now)
    out += ["", "Foremen" + stale_mark(state, "foremen")]
    out += foreman_lines(state, now)
    out += ["", "Servers" + stale_mark(state, "servers")]
    out += server_lines(state, now)
    out += ["", "Paid credit" + stale_mark(state, "pools")]
    out += pool_lines(state, now, tz, credit=True)
    out += ['  ' + openrouter_line(state)]
    out += ["", "Merged and CI"]
    out += merged_lines(state, now)
    out += ["", "Findings" + stale_mark(state, "findings")]
    out += findings_lines(state)
    out += ["", "Ledger anomalies" + stale_mark(state, "ledger")]
    out += ledger_lines(state)
    out += ["", "Chains" + stale_mark(state, "chains")]
    out += chain_lines(state)
    out += ["", "Which model is fit for what" + stale_mark(state, "fit")]
    out += fit_lines(state)
    out += ["", "Cost per merged step" + stale_mark(state, "cost")]
    out += cost_lines(state)
    out += ["", "Quota per merged step" + stale_mark(state, "share")]
    out += share_lines(state)
    plan = state.get("plan", EMPTY_PLAN)
    out += ["", PLAN_TITLE + stale_mark(state, "plan")]
    out += plan_lines(plan)
    out += ["", "Cost model: which pool each role draws"
            + stale_mark(state, "plan")]
    out += pick_lines(plan)
    out += ["", "== PRODUCT ==", ""]
    out += product_lines(state, tz)
    return "\n".join(out) + "\n"


def open_followups(section):
    """The open rows grouped by owner, the orchestrator first.

    Rows keep their file order, and a row flagged not dispatched sorts
    first in its group.
    """
    groups = {}
    for row in section.get("open", []):
        groups.setdefault(row["owner"], []).append(row)
    return [(owner,
             sorted(groups[owner],
                    key=lambda r: r["state"] != NOT_DISPATCHED))
            for owner in sorted(groups, key=lambda o: (
                o != followups.ORCHESTRATOR, o))]


def followup_age(row, today):
    """Whole days from the row's date to `today`; a row dated ahead shows 0.

    The dates are written by hand, so a row can be dated after today; the
    panel shows no negative age.
    """
    return max(0, (today - datetime.date.fromisoformat(row["date"])).days)


def followup_lines(state, today):
    section = state.get("followups", EMPTY_FOLLOWUPS)
    lines = []
    for owner, rows in open_followups(section):
        lines.append("  " + owner)
        lines += ["    %-5s %2dd %-22s %-21s %s" % (
            r["id"], followup_age(r, today), r["trigger"], r["state"],
            followups.shorten(r["what"], FOLLOWUP_WHAT_CHARS))
            for r in rows]
    if not lines:
        lines = ["  (no open follow-up)"]
    closed = section.get("closed", 0)
    if closed:
        lines.append("  %d closed rows are not listed" % closed)
    return lines


def server_lines(state, now):
    lines = []
    for s in state.get("servers", []):
        if s["busy"]:
            text = "busy for %s, %d in flight" % (
                duration(now - base.parse_time(s["since"])),
                s["sessions_in_flight"])
        elif s["since"]:
            text = "idle for %s" % duration(now - base.parse_time(s["since"]))
        else:
            text = "idle (no session on the newest page)"
        if s.get("stale_open"):
            text += ", %d open but silent over %d min" % (
                s["stale_open"], SESSION_SILENT.total_seconds() // 60)
        lines.append("  %-8s %s" % (s["name"], text))
    return lines or ["  (none)"]


def findings_lines(state):
    findings = state.get("findings", {})
    lines = ["  %d open%s" % (findings.get("open", 0), "".join(
        ", %s %d" % kv for kv in sorted(
            findings.get("by_severity", {}).items())))]
    steps = sorted(findings.get("by_step", {}).items(),
                   key=lambda kv: (-sum(kv[1].values()), kv[0]))
    for step, counts in steps[:FINDINGS_STEPS_SHOWN]:
        lines.append("    %-8s %s" % (step, ", ".join(
            "%s %d" % kv for kv in sorted(counts.items()))))
    if len(steps) > FINDINGS_STEPS_SHOWN:
        lines.append("    (+%d more steps)" % (len(steps)
                                              - FINDINGS_STEPS_SHOWN))
    return lines


def ledger_lines(state):
    ledger = state.get("ledger", {"rows": 0, "anomalies": []})
    found = ledger["anomalies"]
    lines = ["  %d rows, %d anomal%s" % (
        ledger["rows"], len(found), "y" if len(found) == 1 else "ies")]
    lines += ["    %-10s %-14s %s" % (a["id"][:10], a["step"][:14], a["text"])
              for a in found[-ANOMALIES_SHOWN:]]
    return lines


def chain_lines(state):
    lines = []
    for c in state.get("chains", []):
        lines.append("  %-20s %s%s" % (
            c["role"], c["first"], "" if c["first"] == c["first_available"]
            else " -> %s" % (c["first_available"] or "nothing available")))
        if c["warning"]:
            lines.append("      ! %s" % c["warning"])
    return lines or ["  (none)"]


def fit_lines(state):
    fit = state.get("fit", {"sources": [], "models": [], "trials": []})
    lines = ["  from " + ", ".join(fit["sources"])]
    for m in fit["models"]:
        lines.append("  %-22s %4d raised (%s)  fixed %d  rejected %d  "
                     "decided %d  open %d" % (
                         m["model"], m["total"], ", ".join(
                             "%s %d" % kv for kv in sorted(
                                 m["raised"].items())),
                         m["fixed"], m["rejected"], m["decided"], m["open"]))
    for t in fit["trials"]:
        lines.append("  %s%s [%s]" % (t["title"], " (draft)" if t["draft"]
                                       else "", t["source"]))
        for row in [t["header"]] + t["rows"][:TRIAL_ROWS_SHOWN]:
            lines.append("      " + " | ".join(row))
        if len(t["rows"]) > TRIAL_ROWS_SHOWN:
            lines.append("      (+%d more rows)"
                         % (len(t["rows"]) - TRIAL_ROWS_SHOWN))
    return lines + ["  note: %s" % n for n in fit.get("notes", [])]


def rounds_text(rounds):
    if rounds is None:
        return "rounds unknown"
    return "%d round%s" % (rounds, "" if rounds == 1 else "s")


def money(usd):
    return "cost unknown" if usd is None else "$%.2f" % usd


def week_text(step):
    """4.5% of week, or why there is no figure."""
    if step["week_pct"] is not None:
        return "%.1f%% of week" % step["week_pct"]
    if step["week_unconverted"]:
        return "%% of week unknown (%d row%s unconverted)" % (
            step["week_unconverted"],
            "" if step["week_unconverted"] == 1 else "s")
    return "no Claude-week rows"


def week_per_step_text(week):
    if week["per_step"] is None:
        return "no merged step has a share of the week"
    return "mean %.1f%% of week per merged step (%d step%s)" % (
        week["per_step"], week["steps"], "" if week["steps"] == 1 else "s")


def week_window_text(window):
    if window["peak_pct"] is None:
        return "week to %s: no meter reading over %d tokens" % (
            window["resets"], window["tokens"])
    if window["pct_per_mtok"] is None:
        return "week to %s: %d%% and no tokens logged" % (
            window["resets"], window["peak_pct"])
    return "week to %s: %d%% over %d tokens (%.1f%% per million)" % (
        window["resets"], window["peak_pct"], window["tokens"],
        window["pct_per_mtok"])


def cost_lines(state):
    cost = state.get("cost", {"sources": [], "steps": [], "groups": []})
    week = cost.get("week", NO_WEEK)
    lines = ["  from " + ", ".join(cost["sources"])]
    for st in cost["steps"]:
        lines.append("  %s  %s  %s  %s  %s" % (
            step_text(state, st["step"]), rounds_text(st["rounds"]),
            money(st["cost_usd"]), week_text(st), ", ".join(st["models"])))
    lines.append("  " + week_per_step_text(week))
    lines += ["  " + week_window_text(w) for w in week["windows"]]
    for g in cost["groups"]:
        lines.append("  %-18s %-18s %2d step%s  %s%s  %s" % (
            g["model"], g["role"], g["steps"], "" if g["steps"] == 1 else "s",
            money(g["cost_usd"]),
            "" if g["cost_per_step"] is None
            else " ($%.2f/step)" % g["cost_per_step"],
            "rounds unknown" if g["rounds_per_step"] is None
            else "%.1f rounds/step" % g["rounds_per_step"]))
    return lines + ["  note: %s" % n for n in cost.get("notes", [])]


def share_week_text(week):
    """One week of a pool: the mean per measured step, or why there is none."""
    ended = "%d measured, %d unmeasured" % (week["measured"],
                                            week["unmeasured"])
    if week["peak_pct"] is None:
        return "unmeasured (no meter reading over %d tokens; %s)" % (
            week["tokens"], ended)
    if week["pct_per_mtok"] is None:
        return "%d%% and no tokens logged" % week["peak_pct"]
    rate = "%d%% over %d tokens (%s%% per million)" % (
        week["peak_pct"], week["tokens"],
        quota_share.number_text(week["pct_per_mtok"]))
    if week["mean_pct"] is None:
        return "no merged step measured (%s); %s" % (ended, rate)
    return "mean %s%% per step (%s); %s" % (
        quota_share.number_text(week["mean_pct"]), ended, rate)


def share_lines(state):
    share = state.get("share", {"sources": [], "pools": [], "steps": []})
    lines = ["  from " + ", ".join(share["sources"])]
    for pool in share["pools"]:
        if not pool["weeks"]:
            lines.append("  %-20s no ledger rows" % pool["pool"])
        for week in pool["weeks"]:
            lines.append("  %-20s week to %s: %s" % (
                pool["pool"], week["resets"], share_week_text(week)))
    for st in share["steps"]:
        lines.append("  %s  %s" % (step_text(state, st["step"]), ", ".join(
            "%s %s" % (pool, quota_share.cell_text(cell, "%"))
            for pool, cell in st["pools"].items()) or "no pool drawn"))
    return lines + ["  note: %s" % n for n in share.get("notes", [])]


def price_text(price, unit):
    if price is None:
        return "no price"
    return "price %.2f%s" % (price, " per $" if unit == "pp per usd" else "")


PLAN_TITLE = "Cost model: reserve and free to spend"


def reserve_basis(entry):
    """(expected merges x points per review, where the points came from) of
    a pool's reserve in words, or None where no reserve is kept."""
    review = entry["review"]
    if review["points"] is None:
        return None
    product = "%.1f expected merges x %s points per review" % (
        entry["expected_merges"], pct_text(review["points"]))
    if review["source"] == "measured":
        return product, "measured on %d reviews" % review["measured"]
    return product, "the default: only %d measured" % review["measured"]


def curve_text(curve):
    """The price at five evenly spaced samples, now to the reset."""
    last = len(curve) - 1
    return " -> ".join("%.2f" % curve[round(i * last / 4)]["price"]
                       for i in range(5))


def spend_forecast_line(forecast):
    if forecast is None:
        return "      no spend rate yet"
    rate = pct_text(forecast["rate_pct_per_day"])
    if forecast["across_now"]:
        return ("      already across the reserve: only deciding reviews may "
                "spend")
    if forecast["crosses"]:
        return ("      at %s points a day it would cross the reserve on %s"
                % (rate, forecast["crosses"]))
    return ("      at %s points a day it would still hold %s%% at the reset, "
            "which lapses unspent" % (
                rate, pct_text(forecast["points"][-1]["remaining_pct"])))


def plan_pool_lines(p):
    reserve = p["reserve"]
    head = "  %-22s %-13s" % (p["pool"], reserve["state"])
    # No reserve is made for a pool with no reading or whose reading is of a
    # window that has ended.
    if reserve["reserve_pct"] is None:
        return [head + reserve["why"]]
    basis = reserve_basis(reserve)
    kept = ("%s, %s" % basis if basis
            else "no reserve is kept: " + reserve["review"]["why"])
    text = head + ("remaining %s%%, reserve %s%% for deciding reviews until "
                   "the reset (%s), free %s%%" % (
                       pct_text(reserve["remaining_pct"]),
                       pct_text(reserve["reserve_pct"]), kept,
                       pct_text(reserve["free_pct"])))
    if reserve["state"] != "open":
        text += "; " + reserve["why"]
    lines = [text, "      resets in %.1f days, %s" % (
        reserve["days_to_reset"], price_text(p["price"], p["unit"])),
        spend_forecast_line(p["spend_forecast"])]
    if p["curve"]:
        lines.append("      price %s at the reset, if nothing more is spent"
                     % curve_text(p["curve"]))
    return lines


def busy_digits(hours):
    """One character an hour: . for none, the count to 9, + for more."""
    return "".join("." if not h["jobs"] else
                   str(h["jobs"]) if h["jobs"] < 10 else "+" for h in hours)


def free_pool_lines(free_pools):
    lines = ["  Free pools, jobs started per hour over the last day (idle "
             "hours there are lost for good):"]
    for f in free_pools:
        lines.append("    %-22s %-34s %s" % (
            f["provider"], "%d jobs, %d of %d hours idle" % (
                f["jobs"], f["idle_hours"], len(f["hours"])),
            busy_digits(f["hours"])))
    return lines


def weekly_pools(plan):
    """The plan's weekly pools: the perishable ones, which keep a reserve.
    The monthly pool is planned and priced but is not spent down by the
    week."""
    return [p for p in plan["pools"] if p["kind"] == "weekly"]


def plan_lines(plan):
    lines = ["  from " + ", ".join(plan["sources"])]
    forecast = plan["forecast"]
    if forecast["merge_rate"] is not None:
        lines.append("  demand: %s queue steps left, %.2f merged steps a day"
                     % ("unknown" if forecast["queue_steps"] is None
                        else forecast["queue_steps"], forecast["merge_rate"]))
    for p in weekly_pools(plan):
        lines += plan_pool_lines(p)
    if not weekly_pools(plan):
        lines.append("  (no weekly pool)")
    if plan["free_pools"]:
        lines += free_pool_lines(plan["free_pools"])
    return lines + ["  note: %s" % n for n in plan["notes"]]


def pick_lines(plan):
    lines = ["  the choice model_chain.py pick makes by expected cost "
             "(pick_cost.py); the figures are in pool points"]
    for pick in plan["picks"]:
        lines.append("  %-18s %-36s %s" % (
            pick["role"], pick["model"] or "no model available",
            "%s  %s" % (pick["pool"], price_text(pick["price"], pick["unit"]))
            if pick["pool"] else ""))
        skipped = "".join("; skipped %s (%s)" % (k["model"], k["why"])
                          for k in pick["skipped"])
        lines.append("      %s%s" % (pick["why"], skipped))
        lines += ["      " + pick_cost.row_text(row)
                  for row in pick.get("candidates", [])]
    return lines if plan["picks"] else ["  (no role has a chain)"]


def merged_lines(state, now):
    lines = []
    main = state.get("main", {})
    if "ahead_of_origin" in main:
        lines.append("  main is %d commits ahead of origin/main"
                     % main["ahead_of_origin"])
    ci = state.get("ci", {}).get("runs", [])
    if ci:
        last = ci[0]
        lines.append("  last CI run: %s %s on %s (%s)" % (
            last["workflow"], last["result"], last["commit"],
            age(state["ci"].get("read_at"), now)))
    return lines or ["  (nothing read)"]


def product_lines(state, tz):
    out = ["Being worked on" + stale_mark(state, "working")]
    for w in state.get("working", []):
        out.append("  %-7s %s" % (w["lane"], step_text(state, w["step"])))
        out.append("      %s%s" % (
            w["state"], ", " + ", ".join(w["workers"]) if w["workers"]
            else ""))
    if not state.get("working"):
        out.append("  (no lane has work)")
    upcoming = state.get("next", {})
    out += ["", "Next" + stale_mark(state, "next")]
    if upcoming.get("milestone"):
        out.append("  Milestone %s still has:" % upcoming["milestone"])
        for entry in upcoming.get("entries", []):
            steps = base.entry_steps(entry)
            out += ["    - %s" % step_text(state, ref) for ref in steps
                    ] or ["    - %s" % entry[:100]]
    out.append("  Queue (README order, not done):")
    for q in upcoming.get("queue", []):
        steps = base.queue_steps(q["text"])
        shown = "; ".join(step_text(state, ref) for ref in steps
                          ) or q["text"][:90]
        out.append("    %-6s [%s] %s" % (q["id"], q["state"], shown))
    out += ["  note: %s" % n for n in upcoming.get("notes", [])]
    landed = state.get("landed", {})
    out += ["", "Landed in the last 7 days" + stale_mark(state, "landed")]
    groups = landed.get("groups", [])
    for g in groups[:LANDED_STEPS_SHOWN]:
        out.append("  %s  %d commit%s, newest %s" % (
            step_text(state, g["step"]), len(g["commits"]),
            "" if len(g["commits"]) == 1 else "s",
            local(g["newest"], tz)))
        out += ["      %s %s" % (c["hash"], c["subject"][:90])
                for c in g["commits"][:LANDED_COMMITS_SHOWN]]
        if len(g["commits"]) > LANDED_COMMITS_SHOWN:
            out.append("      (+%d more)"
                       % (len(g["commits"]) - LANDED_COMMITS_SHOWN))
    if len(groups) > LANDED_STEPS_SHOWN:
        out.append("  (+%d more steps)" % (len(groups) - LANDED_STEPS_SHOWN))
    if not groups:
        out.append("  (no step landed)")
    if landed.get("bookkeeping"):
        out.append("  %s commits not listed" % ", ".join(
            "%d %s" % (n, name) for name, n in sorted(
                landed["bookkeeping"].items(), key=lambda kv: -kv[1])))
    milestones = state.get("milestones", {})
    out += ["", "Milestones" + stale_mark(state, "milestones")]
    for m in milestones.get("rows", []):
        out.append("  %-5s %-34s %d/%d  done when: %s" % (
            m["id"], m["name"][:34], m["done"], m["total"], m["gate"][:90]))
    out += ["  note: %s" % n for n in milestones.get("notes", [])]
    return out


# ---- The page --------------------------------------------------------------

# The status colours are the dataviz skill's fixed status palette (good,
# warning, serious, critical) and its muted ink; a status is never colour
# alone: each chip carries a shape and its words.
PAGE_CSS = r"""
:root {
  --surface: #fcfcfb; --panel: #ffffff; --ink: #0b0b0b; --ink-2: #4a4945;
  --muted: #898781; --grid: #e1e0d9; --border: rgba(11, 11, 11, 0.10);
  --good: #0ca30c; --warning: #fab219; --serious: #ec835a;
  --critical: #d03b3b;
}
@media (prefers-color-scheme: dark) {
  :root {
    --surface: #1a1a19; --panel: #232321; --ink: #f2f1ec; --ink-2: #c3c2b7;
    --grid: #2c2c2a; --border: rgba(255, 255, 255, 0.10);
  }
}
* { box-sizing: border-box; }
body {
  margin: 0; padding: 1rem 1.25rem 3rem; background: var(--surface);
  color: var(--ink); font: 15px/1.45 system-ui, sans-serif;
}
main { max-width: 74rem; margin: 0 auto; }
header { display: flex; flex-wrap: wrap; gap: 0.5rem 1.5rem;
  align-items: baseline; }
h1 { font-size: 1.4rem; margin: 0; }
h2 { font-size: 1rem; margin: 0.6rem 0 0.5rem; }
nav a { display: inline-block; padding: 0.2rem 0.9rem; margin-right: 0.4rem;
  border: 1px solid var(--border); border-radius: 1rem; color: var(--ink);
  text-decoration: none; background: var(--panel); }
nav a:hover { border-color: var(--muted); }
.panel { background: var(--panel); border: 1px solid var(--border);
  border-radius: 0.5rem; padding: 0.8rem 1rem; margin: 0.9rem 0;
  overflow-x: auto; }
.panel > h2:first-child { margin-top: 0; }
.muted { color: var(--muted); }
.errors { color: var(--critical); margin: 0.5rem 0; }
.stale { color: var(--critical); font-size: 0.85em; margin-left: 0.6rem; }
.sources { color: var(--muted); font-size: 0.85em; margin: 0 0 0.5rem; }
.note { color: var(--ink-2); font-size: 0.9em; margin: 0.2rem 0; }
table { border-collapse: collapse; width: 100%; }
th, td { text-align: left; padding: 0.25rem 0.6rem 0.25rem 0;
  border-bottom: 1px solid var(--grid); vertical-align: top; }
th { font-weight: 600; color: var(--ink-2); font-size: 0.85em; }
td.num, th.num { text-align: right; font-variant-numeric: tabular-nums; }
.chip { display: inline-block; white-space: nowrap; padding: 0 0.5rem;
  border: 1px solid var(--border); border-radius: 0.7rem; font-size: 0.85em; }
.chip::before { margin-right: 0.3rem; color: var(--muted); }
.status-on-track::before, .status-ok::before, .status-available::before,
  .status-unused::before, .status-open::before, .status-alive::before,
  .status-moving::before, .status-on::before {
  content: "\2713"; color: var(--good); }
.status-under::before, .status-reviews-only::before, .status-quiet::before,
  .status-fired::before {
  content: "\25BC"; color: var(--warning); }
.status-fired-not-dispatched::before { content: "!"; color: var(--critical); }
.status-over::before, .status-near::before { content: "\25B2";
  color: var(--serious); }
.status-cannot-finish::before, .status-exhausted::before,
  .status-closed::before { content: "\2715"; color: var(--critical); }
.status-paused::before, .status-spent::before, .status-retired::before,
  .status-off::before { content: "\2016"; }
.status-unmetered::before, .status-no-reading::before,
  .status-reset-passed::before, .status-no-window::before { content: "?"; }
.bar { position: relative; width: 12rem; height: 0.7rem; margin-top: 0.3rem;
  background: var(--grid); border-radius: 0.35rem; overflow: hidden; }
.bar .used { position: absolute; left: 0; top: 0; bottom: 0;
  background: var(--muted); }
.bar .elapsed { position: absolute; top: 0; bottom: 0; width: 2px;
  background: var(--ink); }
.status-on-track + .bar .used, .status-ok + .bar .used,
  .status-available + .bar .used { background: var(--good); }
.status-under + .bar .used { background: var(--warning); }
.status-over + .bar .used, .status-near + .bar .used {
  background: var(--serious); }
.status-cannot-finish + .bar .used, .status-exhausted + .bar .used {
  background: var(--critical); }
.busy { font-weight: 600; }
.charts { display: flex; flex-wrap: wrap; gap: 0.6rem 1.2rem; }
figure.plan { margin: 0.4rem 0 0.8rem; }
figure.plan figcaption { font-weight: 600; margin-bottom: 0.2rem; }
svg.chart { width: 20rem; max-width: 100%; height: auto; }
svg.chart .grid { stroke: var(--grid); stroke-width: 1; }
svg.chart .reserve { fill: none; stroke: var(--muted); stroke-width: 2;
  stroke-dasharray: 6 4; }
svg.chart .remaining, svg.chart .price-curve { fill: none; stroke: var(--ink);
  stroke-width: 2; }
svg.chart .forecast { stroke: var(--ink-2); stroke-width: 2;
  stroke-dasharray: 2 3; }
svg.chart .key-reserve { stroke: var(--muted); stroke-width: 2;
  stroke-dasharray: 6 4; }
svg.chart .key-remaining { stroke: var(--ink); stroke-width: 2; }
svg.chart .key-forecast { stroke: var(--ink-2); stroke-width: 2;
  stroke-dasharray: 2 3; }
svg.chart .now, svg.chart .forecast-end { fill: var(--ink);
  stroke: var(--panel); stroke-width: 2; }
svg.chart .cross { fill: var(--panel); stroke: var(--ink); stroke-width: 2; }
svg.chart .busy-bar { fill: var(--ink-2); }
svg.chart .idle-bar { fill: var(--muted); }
svg.chart text { fill: var(--ink-2); font-size: 10px; }
#product { display: none; }
#product:target { display: block; }
body:has(#product:target) #ops { display: none; }
@media print { #product { display: block; } }
"""

# Works out the reading ages once, when the page loads: no timer, no fetch.
PAGE_SCRIPT = """
(function () {
  var now = Date.now();
  var spans = document.querySelectorAll("[data-read]");
  for (var i = 0; i < spans.length; i++) {
    var then = Date.parse(spans[i].getAttribute("data-read"));
    if (isNaN(then)) { continue; }
    var s = (now - then) / 1000;
    var text;
    if (s < 90) { text = "just now"; }
    else if (s < 90 * 60) { text = Math.round(s / 60) + " min ago"; }
    else if (s < 48 * 3600) { text = Math.round(s / 3600) + " h ago"; }
    else { text = Math.round(s / 86400) + " d ago"; }
    spans[i].textContent = spans[i].getAttribute("data-label") + " " + text;
  }
})();
"""

PAGE = string.Template("""<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Mission Control</title>
<style>$css</style>
</head>
<body>
<main>
<header>
<h1>Mission Control</h1>
<nav><a href="#ops">Ops</a><a href="#product">Product</a></nav>
<span class="muted">generated <time datetime="$iso">$generated</time></span>
</header>
$errors
<section id="ops">
$ops
</section>
<section id="product">
$product
</section>
</main>
<script>$script</script>
</body>
</html>
""")

esc = html.escape


def h_age(iso_time, now, label="read"):
    """A reading's age: worded now, and worded again on load by the script."""
    if not iso_time:
        return '<span class="muted">never read</span>'
    return ('<span class="age muted" data-label="%s" data-read="%s">'
            '%s %s</span>' % (label, esc(iso_time), label,
                              esc(ago(iso_time, now))))


def h_stale(state, name):
    if name not in state.get("stale", []):
        return ""
    return '<span class="stale">stale: the last good reading</span>'


def h_panel(title, state, stale_name, body, sources=()):
    shown = ('<p class="sources">from %s</p>' % esc(", ".join(sources))
             if sources else "")
    return '<article class="panel">\n<h2>%s%s</h2>\n%s%s\n</article>' % (
        esc(title), h_stale(state, stale_name), shown, body)


def h_table(header, rows, numeric=()):
    """A table of already-escaped cells; `numeric` columns align right."""
    def cell(tag, i, text):
        return "<%s%s>%s</%s>" % (tag, ' class="num"' if i in numeric else "",
                                  text, tag)
    head = "".join(cell("th", i, esc(h)) for i, h in enumerate(header))
    body = "".join("<tr>%s</tr>\n" % "".join(
        cell("td", i, c) for i, c in enumerate(row)) for row in rows)
    return "<table>\n<tr>%s</tr>\n%s</table>" % (head, body)


def h_step(state, ref):
    """A step's number and title; its full plan heading is the hover title."""
    label, heading = step_label(state.get("titles", {}), ref)
    if not heading:
        return esc(label)
    return '<span title="%s">%s</span>' % (esc(heading), esc(label))


def h_steps(state, refs, separator):
    return separator.join(h_step(state, ref) for ref in refs)


def h_empty(text="nothing"):
    return '<p class="muted">(%s)</p>' % esc(text)


def h_notes(notes):
    return "".join('<p class="note">note: %s</p>' % esc(n) for n in notes)


def pct_text(value):
    return "%g" % round(value, 1)


def h_chip(status):
    return '<span class="chip status-%s">%s</span>' % (
        esc(status.replace(", ", "-").replace(" ", "-")), esc(status))


def h_bar(pool, now):
    """Used against the window's time elapsed; the chip before it colours it."""
    used = pool.get("used_pct")
    if used is None:
        return ""
    elapsed = base.elapsed_pct(pool, now)
    mark = ('<span class="elapsed" style="left:%.1f%%"></span>' % elapsed
            if elapsed is not None else "")
    label = "%s%% used" % pct_text(used)
    if elapsed is not None:
        label += ", %.0f%% of the window elapsed" % elapsed
    return ('<div class="bar" role="img" aria-label="%s">'
            '<span class="used" style="width:%s%%"></span>%s</div>' % (
                esc(label), pct_text(max(0.0, min(100.0, used))), mark))


def h_pool_rows(state, now, tz, credit=False):
    rows = []
    for p in state.get("pools", []):
        if (p["kind"] == "credit") != credit:
            continue
        figures = []
        if p.get("used_usd") is not None:
            figures.append("$%.2f of $%g" % (p["used_usd"], p["ceiling_usd"]))
        elif p.get("balance_usd") is not None:
            figures.append("balance $%.2f" % p["balance_usd"])
        elif p.get("used_pct") is not None:
            figures.append("%d%%" % p["used_pct"])
        if p.get("projected") is not None:
            figures.append("&rarr; %.0f%%" % p["projected"])
        if p.get("need_per_day") is not None and p["status"] in (
                "under", "on track"):
            figures.append("needs %.1f/day" % p["need_per_day"])
        details = [esc(p["note"])] if p.get("note") else []
        if p.get("dry_at"):
            details.append("runs dry %s" % esc(local(p["dry_at"], tz)))
        if p.get("spare") is not None:
            details.append("%.0f points to place before the reset"
                           % p["spare"])
        rows.append([
            esc(p["name"]), esc(p["kind"]),
            h_chip(p["status"]) + h_bar(p, now),
            " ".join(figures),
            esc(local(p["resets"], tz)) if p.get("resets") else "",
            h_age(p.get("read_at"), now),
            "<br>".join(details)])
    return rows


def h_pools(state, now, tz):
    rows = h_pool_rows(state, now, tz)
    return h_panel(
        "Pools on track", state, "pools",
        h_table(["pool", "kind", "status; used (|) against time", "figures",
                 "resets", "reading", ""], rows) if rows else h_empty("none"))


def h_credit(state, now, tz):
    rows = h_pool_rows(state, now, tz, credit=True)
    return h_panel(
        "Paid credit", state, "pools",
        h_table(["credit", "kind", "status; spent (|) against time",
                 "spent", "period ends", "reading", ""], rows)
        if rows else h_empty("none")) + '\n' + h_panel(
            'OpenRouter', state, 'openrouter',
            '<p>%s</p>' % esc(openrouter_line(state)))


def h_followups(state, now, tz):
    section = state.get("followups", EMPTY_FOLLOWUPS)
    today = now.astimezone(tz).date()
    rows = [[esc(owner), esc(r["id"]), "%dd" % followup_age(r, today),
             esc(r["trigger"]),
             esc(followups.shorten(r["what"], FOLLOWUP_WHAT_CHARS)),
             h_chip(r["state"])]
            for owner, group in open_followups(section) for r in group]
    body = (h_table(["owner", "id", "age", "trigger", "what", "state"], rows,
                    numeric=(2,))
            if rows else h_empty("no open follow-up"))
    closed = section.get("closed", 0)
    if closed:
        body += '\n<p class="sources">%d closed rows are not listed</p>' % (
            closed)
    return h_panel("Open follow-ups", state, "followups", body)


def h_waiting(state):
    rows = [[esc(w["kind"]), esc(w["id"]), esc(w["text"]),
             esc(w["provisional"]), esc(w["since"])]
            for w in state.get("waiting", [])]
    body = (h_table(["kind", "id", "what", "provisional ruling", "since"],
                    rows) if rows else h_empty())
    return h_panel("Waiting on russ", state, "waiting", body)


def h_worker(w, now):
    text = esc(worker_line(w, now))
    if w["kind"] == "foreman" and w.get("last_activity"):
        # worker_line words the activity age itself; the script rewrites it.
        head = text.rsplit(", active ", 1)[0]
        return head + " " + h_age(w["last_activity"], now, "active")
    return text


def h_lanes(state, now):
    rows = []
    for lane in state.get("lanes", []):
        counts = []
        if lane.get("ahead"):
            counts.append("+%d" % lane["ahead"])
        elif lane.get("ahead") is None and lane["state"] != "idle":
            counts.append(ahead_unknown(lane))
        if lane.get("dirty"):
            counts.append("dirty")
        workers = "<br>".join(h_worker(w, now) for w in lane.get("workers", []))
        rows.append([esc(lane["lane"]), h_step(state, lane["step"]),
                     esc(lane["state"]), esc(" ".join(counts)), workers])
    return h_panel("Lanes", state, "lanes",
                   h_table(["lane", "step", "state", "", "workers"], rows)
                   if rows else h_empty("none"))


def h_foremen(state, now):
    rows = []
    for r in state.get("foremen", []):
        week = ""
        if r.get("week_before") is not None and r.get(
                "week_after") is not None:
            week = "Claude week %d%% &rarr; %d%%" % (r["week_before"],
                                                    r["week_after"])
        duration_text = ("%.0f min" % (r["duration_s"] / 60)
                         if r.get("duration_s") is not None else "")
        rows.append([
            esc(r["run"]), esc(r["state"]), h_step(state, r.get("step", "")),
            esc(money(r["cost_usd"]) if r.get("cost_usd") is not None
                else ""),
            duration_text, week,
            h_age(r["last_activity"], now, "active")
            if r.get("last_activity") else ""])
    return h_panel("Foremen", state, "foremen",
                   h_table(["run", "state", "step", "cost", "duration",
                            "meter", "last activity"], rows)
                   if rows else h_empty("none in the last day"))


def h_liveness(state, now):
    liveness = state.get("liveness", EMPTY_LIVENESS)
    checked_at = liveness.get("checked_at")
    stale = ""
    if checked_at and now - base.parse_time(checked_at) > LIVENESS_STALE:
        stale = ' <span class="stale">STALE</span>'
    body = '<p>last check %s%s</p>' % (h_age(checked_at, now), stale)
    rows = [[esc(f["name"]), h_chip(f["state"]), esc(f.get("note", ""))]
            for f in liveness.get("foremen", [])]
    body += (h_table(["foreman", "state", "note"], rows)
             if rows else h_empty("no foremen"))
    rows = []
    for p in liveness.get("pools", []):
        rows.append([esc(p["name"]), pct_text(p["used_pct"]) + "%",
                     h_chip(p["plan"]), esc(p.get("note", ""))])
    body += (h_table(["pool", "used", "plan", "note"], rows)
             if rows else h_empty("no pools"))
    escalations = liveness.get("escalations", [])
    body += (h_table(["escalation"], [[esc(e)] for e in escalations])
             if escalations else h_empty("none"))
    return h_panel("Liveness", state, "liveness", body)


def h_servers(state, now):
    rows = []
    for s in state.get("servers", []):
        if s["busy"]:
            status = '<span class="busy">busy</span>'
            detail = "for %s, %d in flight" % (
                duration(now - base.parse_time(s["since"])),
                s["sessions_in_flight"])
        elif s["since"]:
            status, detail = "idle", "for %s" % duration(
                now - base.parse_time(s["since"]))
        else:
            status, detail = "idle", "no session on the newest page"
        if s.get("stale_open"):
            detail += "; %d open but silent over %d min" % (
                s["stale_open"], SESSION_SILENT.total_seconds() // 60)
        rows.append([esc(s["name"]), status, esc(detail),
                     h_age(s.get("read_at"), now)])
    return h_panel("Servers", state, "servers",
                   h_table(["server", "state", "", "reading"], rows)
                   if rows else h_empty("none"))


def h_merged(state, now):
    body = "".join("<p>%s</p>" % esc(line.strip())
                   for line in merged_lines(state, now))
    return h_panel("Merged and CI", state, "ci", body)


def h_findings(state):
    findings = state.get("findings", {})
    steps = sorted(findings.get("by_step", {}).items(),
                   key=lambda kv: (-sum(kv[1].values()), kv[0]))
    rows = [[esc(step), esc(", ".join("%s %d" % kv
                                      for kv in sorted(counts.items())))]
            for step, counts in steps[:FINDINGS_STEPS_SHOWN]]
    body = "<p>%s</p>" % esc(findings_lines(state)[0].strip())
    if rows:
        body += h_table(["step", "open by severity"], rows)
    if len(steps) > FINDINGS_STEPS_SHOWN:
        body += h_empty("+%d more steps" % (len(steps) - FINDINGS_STEPS_SHOWN))
    return h_panel("Findings", state, "findings", body,
                   ["docs/plan/review-findings.tsv"])


def h_ledger(state):
    ledger = state.get("ledger", {"rows": 0, "anomalies": []})
    rows = [[esc(a["id"]), esc(a["step"]), esc(a["kind"]), esc(a["text"])]
            for a in ledger["anomalies"][-ANOMALIES_SHOWN:]]
    body = "<p>%s</p>" % esc(ledger_lines(state)[0].strip())
    if rows:
        body += h_table(["id", "step", "kind", ""], rows)
    return h_panel("Ledger anomalies", state, "ledger", body,
                   [base.LEDGER_SOURCE])


def h_chains(state):
    rows = []
    for c in state.get("chains", []):
        lead = esc(c["first"])
        if c["first"] != c["first_available"]:
            lead += " &rarr; %s" % esc(c["first_available"]
                                       or "nothing available")
        rows.append([esc(c["role"]), lead, esc(c["warning"])])
    return h_panel("Chains", state, "chains",
                   h_table(["role", "leads with", "warning"], rows)
                   if rows else h_empty("none"))


def h_fit(state):
    fit = state.get("fit", {"sources": [], "models": [], "trials": []})
    rows = [[esc(m["model"]), str(m["total"]),
             esc(", ".join("%s %d" % kv
                           for kv in sorted(m["raised"].items()))),
             str(m["fixed"]), str(m["rejected"]), str(m["decided"]),
             str(m["open"])] for m in fit["models"]]
    body = (h_table(["reviewer model", "raised", "by severity", "fixed",
                     "rejected", "decided", "open"], rows,
                    numeric={1, 3, 4, 5, 6})
            if rows else h_empty("no findings"))
    for t in fit["trials"]:
        body += '<h2>%s%s</h2><p class="sources">from %s</p>%s' % (
            esc(t["title"]),
            ' <span class="chip">draft</span>' if t["draft"] else "",
            esc(t["source"]),
            h_table(t["header"], [[esc(c) for c in row] for row in t["rows"]]))
    return h_panel("Which model is fit for what", state, "fit",
                   body + h_notes(fit.get("notes", [])), fit["sources"])


def week_rate_text(window):
    """A week's percent per million tokens, or why there is none."""
    if window["pct_per_mtok"] is not None:
        return "%.1f" % window["pct_per_mtok"]
    return "" if window["peak_pct"] is None else "no tokens logged"


def h_cost(state):
    cost = state.get("cost", {"sources": [], "steps": [], "groups": []})
    week = cost.get("week", NO_WEEK)
    steps = [[h_step(state, st["step"]),
              "" if st["rounds"] is None else str(st["rounds"]),
              esc(money(st["cost_usd"])),
              "%.1f" % st["week_pct"] if st["week_pct"] is not None
              else esc(week_text(st)), esc(", ".join(st["models"]))]
             for st in cost["steps"]]
    windows = [[esc(w["resets"]),
                "" if w["peak_pct"] is None else str(w["peak_pct"]),
                str(w["tokens"]),
                week_rate_text(w)]
               for w in week["windows"]]
    groups = [[esc(g["model"]), esc(g["role"]), str(g["steps"]),
               esc(money(g["cost_usd"])),
               esc(money(g["cost_per_step"])
                   if g["cost_per_step"] is not None else ""),
               "" if g["rounds_per_step"] is None
               else "%.1f" % g["rounds_per_step"]] for g in cost["groups"]]
    body = (h_table(["step", "rounds", "cost", "% of week", "models / roles"],
                    steps, numeric={1, 2, 3})
            if steps else h_empty("no merged step"))
    body += "<p>%s</p>" % esc(week_per_step_text(week))
    if windows:
        body += h_table(["week to", "peak %", "tokens logged", "% per million"],
                        windows, numeric={1, 2, 3})
    if groups:
        body += h_table(["model", "role", "steps", "cost", "per step",
                         "rounds/step"], groups, numeric={2, 3, 4, 5})
    return h_panel("Cost per merged step", state, "cost",
                   body + h_notes(cost.get("notes", [])), cost["sources"])


def h_share_bar(week, widest):
    """The week's mean against the pool's widest, or why there is none."""
    if week["mean_pct"] is None:
        return esc("unmeasured" if week["peak_pct"] is None
                   else "no merged step measured")
    mean = quota_share.number_text(week["mean_pct"])
    return ('<div class="bar" role="img" aria-label="%s%% mean per merged '
            'step"><span class="used" style="width:%.0f%%"></span></div>%s'
            % (mean, 100 * week["mean_pct"] / widest, mean))


def h_share(state):
    share = state.get("share", {"sources": [], "pools": [], "steps": []})
    weeks = []
    for pool in share["pools"]:
        widest = max([w["mean_pct"] or 0 for w in pool["weeks"]] + [1e-9])
        for week in pool["weeks"]:
            weeks.append([
                esc(pool["pool"]), esc(week["resets"]),
                h_share_bar(week, widest), str(week["measured"]),
                str(week["unmeasured"]),
                "" if week["peak_pct"] is None else str(week["peak_pct"]),
                str(week["tokens"]), week_rate_text(week)])
    names = [p["pool"] for p in share["pools"]
             if p["weeks"] or any(p["pool"] in st["pools"]
                                  for st in share["steps"])]
    steps = [[h_step(state, st["step"])] + [
        esc(quota_share.cell_text(st["pools"][pool])) if pool in st["pools"]
        else "" for pool in names] for st in share["steps"]]
    body = (h_table(["pool", "week to", "mean % per measured step (bar: "
                     "against the pool's widest week)", "measured",
                     "unmeasured", "peak %", "tokens logged",
                     "% per million"], weeks, numeric={3, 4, 5, 6, 7})
            if weeks else h_empty("no ledger rows"))
    if steps:
        body += h_table(["step"] + names, steps,
                        numeric=set(range(1, len(names) + 1)))
    return h_panel("Quota per merged step", state, "share",
                   body + h_notes(share.get("notes", [])), share["sources"])


# The cost-model charts are drawn in the SVG's own units and scale to their
# box. The plot area leaves room for the axis labels on the left and the date
# labels and the legend below; the sizes are chosen so that three charts sit
# side by side in a panel, with no outside source. The marks follow the dataviz
# skill's specs: 2px lines, 8px markers (r = 4), a legend for two or more
# series, and the page's own ink, never a colour for a series.
CHART_W, CHART_H = 320, 170
CHART_LEFT, CHART_RIGHT = 40, 300
CHART_TOP, CHART_BOTTOM = 12, 124
CHART_DATES_Y, CHART_LEGEND_Y = 138, 160


def chart_point(when, start, end, value, top):
    """Where the chart puts `value` (0 to `top`) at a time of [start, end]."""
    x = CHART_LEFT + (when - start) / (end - start) * (
        CHART_RIGHT - CHART_LEFT)
    return x, CHART_BOTTOM - value / top * (CHART_BOTTOM - CHART_TOP)


def chart_points(points):
    return " ".join("%.1f,%.1f" % xy for xy in points)


def h_text(x, y, text, anchor="start", css="axis"):
    return '<text class="%s" x="%.1f" y="%.1f" text-anchor="%s">%s</text>' % (
        css, x, y, anchor, esc(text))


def h_chart(kind, pool, label, body):
    return ('<svg class="chart %s" data-pool="%s" viewBox="0 0 %d %d" '
            'role="img" aria-label="%s"><title>%s</title>%s</svg>' % (
                kind, esc(pool), CHART_W, CHART_H, esc(label), esc(label),
                body))


def h_grid(top, labels):
    """The baseline and the full mark (`top`), labelled on the left."""
    out = []
    for value, name in labels:
        y = CHART_BOTTOM - value / top * (CHART_BOTTOM - CHART_TOP)
        out.append('<line class="grid" x1="%d" y1="%.1f" x2="%d" y2="%.1f"/>'
                   % (CHART_LEFT, y, CHART_RIGHT, y))
        out.append(h_text(CHART_LEFT - 4, y + 3, name, "end"))
    return "".join(out)


def h_key(entries):
    """A legend row of (css class, text): a stroke like the series' own."""
    out = []
    x = CHART_LEFT
    for css, text in entries:
        out.append('<line class="key-%s" x1="%d" y1="%d" x2="%d" y2="%d"/>' % (
            css, x, CHART_LEGEND_Y - 3, x + 16, CHART_LEGEND_Y - 3))
        out.append(h_text(x + 20, CHART_LEGEND_Y, text, css="legend"))
        x += 24 + 6 * len(text)
    return "".join(out)


def reserve_label(p):
    """What the reserve chart says to a reader who cannot see it."""
    reserve = p["reserve"]
    label = ("%s: %s%% remaining, %s%% reserved for deciding reviews, %s%% "
             "free" % (p["pool"], pct_text(reserve["remaining_pct"]),
                       pct_text(reserve["reserve_pct"]),
                       pct_text(reserve["free_pct"])))
    forecast = p["spend_forecast"]
    if forecast is None:
        return label + ", no spend forecast"
    if forecast["across_now"]:
        return label + ", already across the reserve"
    if forecast["crosses"]:
        return label + ", would cross the reserve on " + forecast["crosses"]
    return label + ", would still hold %s%% at the reset" % pct_text(
        forecast["points"][-1]["remaining_pct"])


def h_reserve_chart(p):
    """The pool's remaining points over its window against the reserve,
    which falls to 0 at the reset, and the spend forecast."""
    start = base.parse_time(p["window_start"])
    end = base.parse_time(p["resets"])
    left = [(base.parse_time(q["when"]), 100.0 - q["used_pct"])
            for q in p["spent"]]

    def at(when, value):
        return chart_point(when, start, end, value, 100.0)
    now = at(*left[-1])
    body = h_grid(100.0, [(0, "0%"), (100, "100%")])
    body += h_text(CHART_LEFT, CHART_DATES_Y, start.strftime("%m-%d"))
    body += h_text(CHART_RIGHT, CHART_DATES_Y,
                   end.strftime("%m-%d") + " reset", "end")
    if len(left) > 1:
        body += '<polyline class="remaining" points="%s"/>' % chart_points(
            at(*q) for q in left)
    body += '<polyline class="reserve" points="%s"/>' % chart_points(
        at(base.parse_time(q["when"]), q["reserve_pct"])
        for q in p["reserve_curve"])
    keys = [("remaining", "remaining"), ("reserve", "reserve")]
    forecast = p["spend_forecast"]
    if forecast is not None:
        first, last = (at(base.parse_time(q["when"]), q["remaining_pct"])
                       for q in (forecast["points"][0],
                                 forecast["points"][-1]))
        body += ('<line class="forecast" x1="%.1f" y1="%.1f" x2="%.1f" '
                 'y2="%.1f"/>' % (first + last))
        body += '<circle class="%s" cx="%.1f" cy="%.1f" r="4"/>' % (
            ("cross" if forecast["crosses"] else "forecast-end",) + last)
        keys.append(("forecast", "forecast"))
    body += '<circle class="now" cx="%.1f" cy="%.1f" r="4"/>' % now
    return h_chart("reserve", p["pool"], reserve_label(p),
                   body + h_key(keys))


def h_price_chart(p):
    """The pool's price from now to its reset, falling to zero there."""
    curve = [(base.parse_time(q["when"]), q["price"]) for q in p["curve"]]
    top = max([1.0] + [v for _, v in curve])

    def at(when, value):
        return chart_point(when, curve[0][0], curve[-1][0], value, top)
    now = at(*curve[0])
    body = h_grid(top, [(0, "0"), (1, "1")])
    body += h_text(CHART_LEFT, CHART_DATES_Y, "now")
    body += h_text(CHART_RIGHT, CHART_DATES_Y, "reset", "end")
    body += '<polyline class="price-curve" points="%s"/>' % chart_points(
        at(*q) for q in curve)
    body += '<circle class="now" cx="%.1f" cy="%.1f" r="4"/>' % now
    body += h_text(now[0] + 8, now[1] - 6, "%.2f now" % curve[0][1])
    label = "%s price: %.2f now, falling to 0 at the reset" % (
        p["pool"], curve[0][1])
    return h_chart("price", p["pool"], label, body)


def h_pool_charts(p):
    charts = ""
    if (p["spent"] and p["reserve"]["reserve_pct"] is not None
            and p["window_start"] and p["resets"]):
        charts += h_reserve_chart(p)
    if p["curve"]:
        charts += h_price_chart(p)
    if not charts:
        return ""
    return '<figure class="plan"><figcaption>%s %s</figcaption>%s</figure>' % (
        esc(p["pool"]), h_chip(p["reserve"]["state"]), charts)


def h_busy_chart(f):
    """A free pool's jobs started in each hour of the last day: a bar per
    hour with jobs, a stub per idle hour."""
    top = max(1, max(h["jobs"] for h in f["hours"]))
    slot = (CHART_RIGHT - CHART_LEFT) / len(f["hours"])
    body = h_grid(float(top), [(0, "0"), (top, str(top))])
    for k, hour in enumerate(f["hours"]):
        x = CHART_LEFT + k * slot + 1
        if hour["jobs"]:
            height = hour["jobs"] / top * (CHART_BOTTOM - CHART_TOP)
            body += ('<rect class="busy-bar" x="%.1f" y="%.1f" width="%.1f" '
                     'height="%.1f"/>' % (x, CHART_BOTTOM - height, slot - 2,
                                          height))
        else:
            body += ('<rect class="idle-bar" x="%.1f" y="%.1f" width="%.1f" '
                     'height="2"/>' % (x, CHART_BOTTOM - 2, slot - 2))
    body += h_text(CHART_LEFT, CHART_DATES_Y, "%d hours ago" % len(f["hours"]))
    body += h_text(CHART_RIGHT, CHART_DATES_Y, "now", "end")
    label = "%s: %d jobs in the last %d hours, %d of %d hours idle" % (
        f["provider"], f["jobs"], len(f["hours"]), f["idle_hours"],
        len(f["hours"]))
    return h_chart("busy", f["provider"], label, body)


def h_free_pools(free_pools):
    """The row of busy charts, and the table of what they draw."""
    if not free_pools:
        return ""
    charts = "".join(h_busy_chart(f) for f in free_pools)
    rows = [[esc(f["provider"]), str(f["jobs"]), str(f["idle_hours"])]
            for f in free_pools]
    return ('<figure class="plan"><figcaption>Free pools: jobs started per '
            'hour over the last day</figcaption><p class="note">The pools '
            'are free and rate limited, so idle hours here are lost for '
            'good. Jobs are the ledger\'s rows: work it does not record is '
            'not counted.</p><div class="charts">%s</div>%s</figure>' % (
                charts, h_table(["pool", "jobs", "idle hours"], rows,
                                numeric={1, 2})))


def reserve_cell(reserve):
    """What the reserve is for, and why it is not kept or the gate not open."""
    basis = reserve_basis(reserve)
    text = ("deciding reviews until the reset: %s (%s)" % basis if basis
            else "no reserve is kept: " + reserve["review"]["why"])
    if reserve["state"] != "open":
        text += "; " + reserve["why"]
    return esc(text)


def h_plan(state):
    plan = state.get("plan", EMPTY_PLAN)
    rows = []
    for p in weekly_pools(plan):
        reserve = p["reserve"]
        if reserve["reserve_pct"] is None:
            rows.append([esc(p["pool"]), h_chip(reserve["state"]), "", "", "",
                         "", "", esc(reserve["why"])])
            continue
        rows.append([
            esc(p["pool"]), h_chip(reserve["state"]),
            pct_text(reserve["remaining_pct"]),
            pct_text(reserve["reserve_pct"]), pct_text(reserve["free_pct"]),
            "%.1f" % reserve["days_to_reset"],
            "" if p["price"] is None else "%.2f" % p["price"],
            reserve_cell(reserve)])
    body = ('<p class="note">A pool that resets unspent is lost, so it is '
            'spent fully and in bursts. What must not happen is running out '
            'of what only it can do: the deciding reviewer is of another '
            'family than the author. So each pool keeps a reserve for '
            'deciding reviews until its reset, and the rest is free. The '
            'chart is the points remaining (solid) against that reserve '
            '(dashed), which falls to 0 at the reset; the dotted line carries '
            'the spend rate of the last hours on, to where it would cross '
            'the reserve. The second chart is the pool\'s price falling to '
            'zero at the reset, if nothing more is spent.</p>')
    charts = "".join(h_pool_charts(p) for p in weekly_pools(plan))
    body += '<div class="charts">%s</div>' % charts if charts else ""
    body += (h_table(["pool", "gate", "remaining %", "reserve %", "free %",
                      "reset in (days)", "price", "reserve for"], rows,
                     numeric=set(range(2, 7)))
             if rows else h_empty("no weekly pool"))
    body += h_free_pools(plan["free_pools"])
    return h_panel(PLAN_TITLE, state, "plan",
                   body + h_notes(plan["notes"]), plan["sources"])


def h_picks(state):
    plan = state.get("plan", EMPTY_PLAN)
    rows = []
    for pick in plan["picks"]:
        why = esc(pick["why"]) + "".join(
            "<br>skipped %s (%s)" % (esc(k["model"]), esc(k["why"]))
            for k in pick["skipped"]) + "".join(
            "<br>%s" % esc(pick_cost.row_text(row))
            for row in pick.get("candidates", []))
        rows.append([esc(pick["role"]), esc(pick["model"] or "no model"),
                     esc(pick["pool"] or ""),
                     esc(price_text(pick["price"], pick["unit"])
                         if pick["pool"] else ""), why])
    body = ('<p class="note">The pick is the choice <code>model_chain.py '
            'pick</code> makes by expected cost: the cheapest total of the '
            'pool\'s price times the cost of a merged step there, plus a '
            'penalty for each tier below the best, among the models no mark '
            'or paused pool blocks. A role that declares no tiers goes by '
            'chain order. Figures are in pool points.</p>')
    body += (h_table(["role", "model", "pool", "price", "why"], rows)
             if rows else h_empty("no role has a chain"))
    return h_panel("Cost model: which pool each role draws", state, "plan",
                   body)


def h_working(state):
    rows = [[esc(w["lane"]), h_step(state, w["step"]),
             esc(w["state"] + (", " + ", ".join(w["workers"])
                               if w["workers"] else ""))]
            for w in state.get("working", [])]
    return h_panel("Being worked on", state, "working",
                   h_table(["lane", "step", ""], rows)
                   if rows else h_empty("no lane has work"))


def h_next(state):
    upcoming = state.get("next", {})
    body = ""
    if upcoming.get("milestone"):
        body += "<p>Milestone %s still has:</p><ul>%s</ul>" % (
            esc(upcoming["milestone"]), "".join(
                '<li title="%s">%s</li>' % (esc(e), h_steps(
                    state, base.entry_steps(e), "<br>") or esc(e[:100]))
                for e in upcoming.get("entries", [])))
    queue = [[esc(q["id"]), esc(q["state"]),
              h_steps(state, base.queue_steps(q["text"]), "<br>")
              or esc(q["text"][:90])]
             for q in upcoming.get("queue", [])]
    body += "<p>Queue (README order, not done):</p>" + (
        h_table(["id", "state", ""], queue) if queue else h_empty())
    return h_panel("Next", state, "next",
                   body + h_notes(upcoming.get("notes", [])))


def h_landed(state, tz):
    landed = state.get("landed", {})
    groups = landed.get("groups", [])
    rows = []
    for g in groups[:LANDED_STEPS_SHOWN]:
        commits = "<br>".join(
            esc("%s %s" % (c["hash"], c["subject"][:90]))
            for c in g["commits"][:LANDED_COMMITS_SHOWN])
        if len(g["commits"]) > LANDED_COMMITS_SHOWN:
            commits += "<br>(+%d more)" % (len(g["commits"])
                                           - LANDED_COMMITS_SHOWN)
        rows.append([h_step(state, g["step"]), str(len(g["commits"])),
                     esc(local(g["newest"], tz)), commits])
    body = (h_table(["step", "commits", "newest", ""], rows, numeric={1})
            if rows else h_empty("no step landed"))
    if len(groups) > LANDED_STEPS_SHOWN:
        body += h_empty("+%d more steps" % (len(groups) - LANDED_STEPS_SHOWN))
    if landed.get("bookkeeping"):
        body += '<p class="muted">%s commits not listed</p>' % esc(
            ", ".join("%d %s" % (n, name) for name, n in sorted(
                landed["bookkeeping"].items(), key=lambda kv: -kv[1])))
    return h_panel("Landed in the last 7 days", state, "landed", body)


def h_milestones(state):
    milestones = state.get("milestones", {})
    rows = [[esc(m["id"]), esc(m["name"]), "%d/%d" % (m["done"], m["total"]),
             esc(m["gate"])] for m in milestones.get("rows", [])]
    body = (h_table(["", "milestone", "done", "done when"], rows, numeric={2})
            if rows else h_empty("none"))
    return h_panel("Milestones", state, "milestones",
                   body + h_notes(milestones.get("notes", [])))


def render_html(state, tz):
    """The whole page for a state: one file, no network, no timer."""
    now = base.parse_time(state["generated"])
    errors = "".join('<p class="errors">! %s</p>' % esc(e)
                     for e in state.get("errors", []))
    ops = "\n".join([
        h_followups(state, now, tz), h_pools(state, now, tz),
        h_waiting(state),
        h_lanes(state, now),
        h_foremen(state, now), h_liveness(state, now),
        h_servers(state, now), h_credit(state, now, tz),
        h_merged(state, now), h_findings(state), h_ledger(state),
        h_chains(state), h_fit(state), h_cost(state),
        h_share(state), h_plan(state), h_picks(state)])
    product = "\n".join([h_working(state), h_next(state), h_landed(state, tz),
                         h_milestones(state)])
    return PAGE.substitute(
        css=PAGE_CSS, script=PAGE_SCRIPT, errors=errors, ops=ops,
        product=product, iso=esc(state["generated"]),
        generated=esc(local(state["generated"], tz)))


# ---- command line ----------------------------------------------------------


def main(argv, stdout=sys.stdout, stderr=sys.stderr, env=None):
    """Runs one command; returns the exit code (0, 1 or 2)."""
    parser = argparse.ArgumentParser(prog="dashboard.py", description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    refresh_parser = commands.add_parser(
        "refresh", help="collect everything and write state.json")
    refresh_parser.add_argument(
        "--read-meters", action="store_true",
        help="also read the Claude and agy usage meters now, in the "
        "foreground (up to 90 s and 120 s)")
    commands.add_parser("show", help="print both views from state.json")
    try:
        with contextlib.redirect_stderr(stderr):
            args = parser.parse_args(argv)
    except SystemExit as e:
        return e.code
    env = env or Env.from_environ(os.environ)
    env.stderr = stderr
    if args.command == "show":
        return show(env, stdout, stderr)
    try:
        with lanes.lock(env):
            state = refresh(env, read_meters=args.read_meters)
            write_page(env, state, stderr)
    except OSError as e:
        stderr.write("dashboard: refresh: %s\n" % e)
        return 1
    for line in state["errors"]:
        stderr.write(line + "\n")
    return 0


def write_page(env, state, stderr):
    """Writes index.html; a kept section the page cannot read is reported.

    A section kept from an older run may have another shape than this
    version's renderer reads, and the state file is already written.
    """
    try:
        page = render_html(state, lanes.local_timezone(env))
    except (KeyError, TypeError, ValueError, AttributeError) as e:
        stderr.write("dashboard: index.html not rewritten: %s: %s\n"
                     % (type(e).__name__, e))
        return
    lanes.write_atomic(env.path("index.html"), page)


def show(env, stdout, stderr):
    path = env.path("state.json")
    try:
        state = lanes.load_json(path, None)
    except (OSError, ValueError) as e:
        stderr.write("dashboard: show: %s: %s\n" % (path, e))
        return 1
    if state is None:
        stderr.write("dashboard: show: no %s; run `dashboard.py refresh` "
                     "first\n" % path)
        return 1
    stdout.write(render_text(state, lanes.local_timezone(env)))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
