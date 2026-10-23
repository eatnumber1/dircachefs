#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Mission Control, the second dashboard (plan step 25.94, slice A).

Two views of the project, Ops (are the pools on track, what is waiting on russ,
which lanes and foremen are busy) and Product (what is being worked on, what is
next, what landed this week, how far each milestone is), collected into one
state file and printed as text:

    dashboard.py refresh [--read-meters]   collect, write state.json
    dashboard.py show                      print both views from state.json

State lives in $DCFS_DASHBOARD_DIR (default ~/.cache/dcfs-dashboard):
state.json and pools_history.json, beside the files dashboard_lanes.py keeps.
The pools are configured in ~/.config/dcfs/pools.toml (or $DCFS_POOLS); see
testdata/pools.example.toml. Nothing here polls, retries or leaves a process
running: `refresh` reads what is on disk and asks a few commands once, and
only `--read-meters` waits (in the foreground, with the deadlines
dashboard_lanes.py uses) for the two usage meters. See README.md in this
directory.
"""

import argparse
import contextlib
import copy
import dataclasses
import datetime
import io
import json
import os
import re
import subprocess
import sys
import tomllib

# python3 -I does not put the script's directory on sys.path.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dashboard_lanes as lanes  # noqa: E402
import review_findings  # noqa: E402

UTC = datetime.timezone.utc
DAY = datetime.timedelta(days=1)

QUESTION_COLUMNS = ["id", "date", "kind", "text", "provisional", "status"]
QUESTION_KINDS = {"question", "approval", "review", "denial"}

POOL_KINDS = {"weekly", "monthly", "session", "daily"}
USAGE_METERS = {"claude_usage", "agy"}
# No collector reads these yet (the pools using them are shown unmetered).
UNREAD_METERS = {"opencode_cost", "server"}
POOL_METERS = USAGE_METERS | UNREAD_METERS | {"availability_mark"}
DEFAULT_WINDOW_DAYS = {"weekly": 7, "monthly": 30}
# Spend each subscription fully: docs/plan/process.md, rule-pace-claude-quota.
DEFAULT_TARGET = 95
UNDER_MARGIN = 10
# The pace is the slope of the last day of readings (the design, "How on
# track is computed").
PACE_WINDOW = DAY
# Foreman runs idle longer than a day are history, not the day's picture.
RUN_LISTED = DAY
LANDED_DAYS = 7
# What fits a terminal screen beside the other panels.
NEXT_SHOWN = 8
LANDED_STEPS_SHOWN = 12
LANDED_COMMITS_SHOWN = 3
OPENCODE_PER_LANE = 3
TITLE_CHARS = 60

# What the design lists and slice 25.94b collects.
PENDING = ["servers", "paid credit", "ledger anomalies", "chains"]

FOREMAN_VALUE_FLAGS = {
    "--model", "--review-model", "--out", "--agy-bin", "--git-bin",
    "--backend", "--effort", "--claude-bin", "--claude-usage-cmd", "--parent",
    "--min-weekly-pct",
}


class CollectorError(Exception):
    """A source could not be read; the message goes to `errors`."""


# The failures a collector can reach: a command that failed (CollectorError),
# a file that is missing or unreadable (OSError), text or JSON or TOML that is
# malformed (ValueError), and JSON that lacks a key or has another shape
# (KeyError, TypeError, AttributeError).
COLLECT_ERRORS = (CollectorError, OSError, ValueError, KeyError, TypeError,
                  AttributeError)


@dataclasses.dataclass
class Env(lanes.Env):
    lane_roots: list = dataclasses.field(default_factory=list)
    foreman_runs: str = ""
    availability: str = ""
    pools_path: str = ""
    read_meters: bool = False

    @classmethod
    def from_environ(cls, environ):
        base = lanes.Env.from_environ(environ)
        home = environ.get("HOME", "/")
        values = {f.name: getattr(base, f.name)
                  for f in dataclasses.fields(lanes.Env)}
        cache = os.path.join(home, ".cache", "dcfs")
        return cls(
            **values,
            lane_roots=[base.lanes_root,
                        os.path.join(home, "Sources", "dircachefs-lanes")],
            foreman_runs=os.path.join(cache, "foreman-runs"),
            availability=os.path.join(cache, "model_availability.json"),
            pools_path=environ.get("DCFS_POOLS", os.path.join(
                home, ".config", "dcfs", "pools.toml")),
        )

    def plan_path(self, *parts):
        return os.path.join(self.main_repo, "docs", "plan", *parts)


def fmt(when):
    return when.astimezone(UTC).strftime("%Y-%m-%dT%H:%M:%SZ")


def parse_time(text):
    return lanes.parse_iso_datetime(text)


def now_of(env):
    return lanes.get_current_datetime(env)


def mtime_of(path):
    return datetime.datetime.fromtimestamp(os.path.getmtime(path), UTC)


def run(env, cmd, **kwargs):
    """The stdout of cmd; a failure becomes a CollectorError."""
    err = io.StringIO()
    out = lanes.run_meter(
        cmd, env.runner or subprocess.run,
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
        for key in ("target", "window_days", "cap_5h", "cap_week"):
            check_number(pool, key, index)
        pools.append(dict(pool))
    return {"lane_roots": [expand_home(r, home)
                           for r in raw.get("lane_roots", [])],
            "pools": pools}


def env_home(env):
    return env.environ.get("HOME") or os.path.expanduser("~")


def lane_roots(env):
    """The config's lane roots; the environment's if the config is unusable.

    A broken config is reported by the pools collector, and must not also
    hide the lanes.
    """
    try:
        roots = load_pools(env.pools_path, env_home(env))["lane_roots"]
    except (OSError, ValueError):
        return env.lane_roots
    return roots or env.lane_roots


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
    }
    marked = mark is not None and parse_time(mark["until"]) > now
    if pool["meter"] in UNREAD_METERS:
        out.update(status="unmetered",
                   note="the %s meter is read by 25.94b" % pool["meter"])
    elif pool["kind"] == "daily":
        judge_daily(out, mark if marked else None, now)
    elif marked:
        out.update(status="paused", note="%s, until %s"
                   % (mark.get("reason", "marked unavailable"), mark["until"]))
        if reading is not None:
            out.update(used_pct=reading["used_pct"])
    elif reading is None:
        out["status"] = ("unmetered" if pool["meter"] == "availability_mark"
                         else "no reading")
    else:
        judge_window(out, pool, reading, history, now)
    return out


def judge_daily(out, mark, now):
    midnight = now.astimezone(UTC).replace(
        hour=0, minute=0, second=0, microsecond=0)
    out.update(window_start=fmt(midnight), resets=fmt(midnight + DAY))
    if mark is not None:
        out.update(status="spent", note="%s, until %s"
                   % (mark.get("reason", "marked unavailable"), mark["until"]))
        return
    left = (midnight + DAY - now).total_seconds() / 3600
    out.update(status="unused", note="%.1f h left before UTC midnight" % left)


def pace_of(history, reading, start, now, used, elapsed_days):
    """Percent points per day: the last day's slope, else the window's mean."""
    read_at = parse_time(reading["read_at"])
    recent = sorted(
        (parse_time(h["when"]), h["used_pct"]) for h in history
        if max(start, now - PACE_WINDOW) <= parse_time(h["when"]) < read_at)
    if recent:
        span = (read_at - recent[0][0]) / DAY
        return max(0.0, (used - recent[0][1]) / span)
    if elapsed_days <= 0:
        return 0.0
    return max(0.0, used / elapsed_days)


def judge_window(out, pool, reading, history, now):
    used = reading["used_pct"]
    resets = parse_time(reading["resets"])
    out.update(used_pct=used, resets=reading["resets"],
               read_at=reading["read_at"])
    if resets <= now:
        out["status"] = "reset passed"
        return
    if pool["kind"] == "session":
        out["status"] = "exhausted" if used >= 100 else "available"
        return
    window_days = pool.get("window_days", DEFAULT_WINDOW_DAYS[pool["kind"]])
    start = resets - datetime.timedelta(days=window_days)
    out["window_start"] = fmt(start)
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
        out.update(status="over", dry_at=fmt(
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
    quota = env.path("quota.json")
    if os.path.isfile(quota):
        found.append((mtime_of(quota), "quota.json",
                      lanes.load_json(quota, [])))
    if env.read_meters:
        now = now_of(env)
        # The deadlines are dashboard_lanes.quota's: the meters cannot say
        # they are stuck, and agy has timed out at 120 s (style 1.11).
        for source, cmd, kwargs in (
                ("live claude_usage",
                 ["python3", "-I", "tools/agents/claude_usage.py"],
                 {"cwd": env.main_repo, "timeout": 90}),
                ("live agy", ["agy", "-p", "/usage"], {"timeout": 120})):
            try:
                found.append((now, source,
                              parse_panels(env, run(env, cmd, **kwargs),
                                           now)))
            except CollectorError as e:
                state["errors"].append("pools: %s" % e)
    return sorted(found, key=lambda c: c[0])


def parse_panels(env, text, read):
    """The usage rows in a panel read at `read`.

    A reset time like "6:20am" means the next one after the reading, so the
    parser's clock is the reading's, not now.
    """
    at = dataclasses.replace(env, now=lambda: fmt(read), stderr=io.StringIO())
    return lanes.parse_claude_usage(text, at) + lanes.parse_agy_usage(text)


def newest_reading(candidates, row_name):
    for read, source, rows in reversed(candidates):
        for row in rows:
            if row.get("pool") == row_name:
                return {"used_pct": row["used_pct"], "resets": row["resets"],
                        "read_at": fmt(read), "source": source}
    return None


def vet_reading(env, state, pool, reading, history):
    """The reading to judge: the new one, or the last good one if it fell.

    A weekly figure never falls before its reset, so a lower one is a
    misread meter (dashboard_lanes.week_reading_ok).
    """
    if pool["kind"] not in ("weekly", "monthly") or reading is None:
        return reading
    err = io.StringIO()
    budget = [{"when": h["when"], "actual": h["used_pct"]} for h in history]
    if lanes.week_reading_ok(budget, reading,
                             dataclasses.replace(env, stderr=err)):
        return reading
    state["errors"].append("pools: %s" % " ".join(err.getvalue().split()))
    if not history:
        return None
    last = max(history, key=lambda h: h["when"])
    return {"used_pct": last["used_pct"], "resets": last["resets"],
            "read_at": last["when"], "source": "history"}


def collect_pools(env, state):
    config = load_pools(env.pools_path, env_home(env))
    now = now_of(env)
    marks = {}
    marks_read = None
    if os.path.isfile(env.availability):
        marks = lanes.load_json(env.availability, {}).get("marks", {})
        marks_read = fmt(mtime_of(env.availability))
    history_path = env.path("pools_history.json")
    history = [h for h in lanes.load_json(history_path, [])
               if parse_time(h["when"]) >= now - lanes.WEEK]
    candidates = meter_candidates(env, state)
    rows = []
    additions = []
    for pool in config["pools"]:
        mine = [h for h in history if h["pool"] == pool["name"]]
        reading = None
        if pool["meter"] in USAGE_METERS:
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
        row = judge_pool(pool, reading, mine, marks.get(pool.get("mark")), now)
        if reading is not None:
            row["source"] = reading["source"]
        elif pool["meter"] == "availability_mark":
            row.update(source="model_availability.json", read_at=marks_read)
        rows.append(row)
    lanes.write_atomic(history_path, json.dumps(history + additions,
                                                indent=2) + "\n")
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
    return fmt(boot + datetime.timedelta(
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
    return fmt(datetime.datetime.fromtimestamp(max(times), UTC))


def collect_opencode(env, state):
    """Subagent sessions of the OpenCode service, newest first."""
    # The deadline bounds a wedged service: the request has no way to say it
    # is stuck (style 1.11).
    data = json.loads(run(env, ["opencode", "api", "get", "/api/session"],
                          timeout=30))["data"]
    sessions = []
    for s in data:
        if not s.get("parentID"):
            continue
        model = s.get("model", {})
        sessions.append({
            "id": s["id"], "agent": s.get("agent", ""),
            "provider": model.get("providerID", ""),
            "model": model.get("id", ""), "variant": model.get("variant", ""),
            "updated": fmt(datetime.datetime.fromtimestamp(
                s["time"]["updated"] / 1000, UTC)),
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


def count_ahead(env, lane_path, main_sha):
    if main_sha is None:
        return None
    try:
        return int(git(env, lane_path, "rev-list", "--count",
                       main_sha + "..HEAD"))
    except (CollectorError, ValueError):
        return None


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
    recent = [s for s in sessions
              if os.path.realpath(s["directory"]) == real
              or os.path.realpath(s["directory"]).startswith(real + os.sep)]
    for s in recent[:OPENCODE_PER_LANE]:
        workers.append({
            "kind": "opencode", "agent": s["agent"], "provider": s["provider"],
            "model": s["model"], "variant": s["variant"],
            "updated": s["updated"], "title": s["title"]})
    return workers


def collect_lanes(env, state):
    try:
        main_sha = git(env, env.main_repo, "rev-parse", "main").strip()
    except CollectorError:
        main_sha = None
    foremen = scan_foremen(env)
    agy = lanes.agy_processes(env)
    sessions = state.get("opencode", [])
    rows = []
    for _, _, root, name in lane_checkouts(lane_roots(env)):
        path = os.path.join(root, name)
        row = {"lane": name, "path": path, "root": root, "branch": "",
               "step": "", "ahead": None, "dirty": None, "state": "idle",
               "workers": []}
        try:
            branch = lanes.lane_branch(path)
        except OSError:  # not a checkout: listed empty
            rows.append(row)
            continue
        row["branch"] = branch or ""
        row["step"] = lanes.step_of(branch) if branch else "detached"
        row["ahead"] = count_ahead(env, path, main_sha)
        row["dirty"] = lane_dirty(env, path)
        row["workers"] = lane_workers(env, path, foremen, agy, sessions)
        busy = any(w["kind"] in ("foreman", "agy") for w in row["workers"])
        if busy:
            row["state"] = "working"
        elif branch and branch != "main" and row["ahead"] is None:
            row["state"] = "unknown"
        elif branch and branch != "main" and row["ahead"] > 0:
            row["state"] = "awaiting review or merge"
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
                             or now - parse_time(last) > RUN_LISTED):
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
                       backend=proc["backend"])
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
    for lane in state.get("lanes", []):
        if lane["state"] == "awaiting review or merge":
            waiting.append({
                "kind": "review", "id": lane["lane"], "since": "",
                "text": "%s is %d commits ahead of main"
                % (lane["branch"], lane["ahead"]),
                "provisional": "", "where": lane["path"]})
    return waiting


def collect_main(env, state):
    ahead = git(env, env.main_repo, "rev-list", "--count", "origin/main..main")
    return {"ahead_of_origin": int(ahead)}


def collect_ci(env, state):
    path = env.path("ci.json")
    if not os.path.isfile(path):
        return {"read_at": None, "runs": []}
    return {"read_at": fmt(mtime_of(path)), "runs": lanes.load_json(path, [])}


def collect_findings(env, state):
    lines = read_plan_file(env, "review-findings.tsv").split("\n")
    if lines[0] + "\n" != review_findings.TSV_HEADER:
        raise ValueError("review-findings.tsv: unexpected header")
    columns = review_findings.TSV_HEADER.rstrip("\n").split("\t")
    severity = columns.index("severity")
    outcome = columns.index("outcome")
    by_severity = {}
    for line in lines[1:]:
        fields = line.split("\t")
        if (len(fields) != len(columns) or fields[outcome]
                or fields[severity] == "none"):
            continue
        by_severity[fields[severity]] = by_severity.get(
            fields[severity], 0) + 1
    return {"open": sum(by_severity.values()), "by_severity": by_severity}


# ---- Product: plan, README -------------------------------------------------

STEP_HEADING = re.compile(r"^## (\d+\.\d+[a-z]?)(?=\s|$)")
STEP_ID = re.compile(r"\d+\.\d+[a-z]?")
QUEUE_ITEM = re.compile(r"^(\d+[a-z]?\d*(?:-\d+)?)\.\s+(.*)$")
GROUP = re.compile(r"^(M\d+(?:\.\d+)?)\b")
LEAD_IN = re.compile(r"^then in this order:\s*")
DONE_IN_PARENS = re.compile(r"\([^)]*\bdone\b")
MERGED_IN_PARENS = re.compile(r"\([^)]*\bmerged\b")
QUEUED = re.compile(r"(?:Queued|Not started)\.?$", re.IGNORECASE)
DONE_EARLY = re.compile(r"^.{0,150}\bdone\b", re.DOTALL)
DONE_LAST = re.compile(r"\. (?:Done|Merged)\b[^\n]*$")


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
    match = STEP_ID.match(step)
    if not match:
        return ""
    step_id = match.group(0)
    return headings.get(step_id) or (
        headings.get(step_id[:-1]) if step_id[-1].isalpha() else "") or ""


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


def section(text, title):
    """The lines under the `## title...` heading, up to the next `## `."""
    lines = text.splitlines()
    for start, line in enumerate(lines):
        if line.startswith("## " + title):
            for end in range(start + 1, len(lines)):
                if lines[end].startswith("## "):
                    return lines[start + 1:end]
            return lines[start + 1:]
    return None


def parse_milestones(text):
    """The README's milestone table: steps marked done against steps listed.

    {"rows": [{id, name, entries: [{text, done}], done, total, gate}],
     "notes": [...]}. The Steps cell is free text, so the count has rules
    (see the first note): they are stated in the notes, not guessed past.
    """
    lines = section(text, "Milestones")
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


def queue_state(text):
    text = text.strip()
    if QUEUED.search(text):
        return "queued"
    if DONE_EARLY.search(text) or DONE_LAST.search(text):
        return "done"
    return "unmarked"


def parse_queue(text):
    """The README's numbered queue, with each item's state.

    Returns {"items": [{id, group, text, state}], "notes": [...]}. An item's
    state comes from its status words only.
    """
    lines = section(text, "Queue")
    if lines is None:
        return {"items": [], "notes": ["the README has no Queue section"]}
    items = []
    group = ""
    current = None
    for line in lines:
        match = QUEUE_ITEM.match(line)
        if match:
            current = {"id": match.group(1), "group": group,
                       "text": match.group(2).strip()}
            items.append(current)
        elif line[:1].isspace() and line.strip() and current:
            current["text"] += " " + line.strip()
        else:
            current = None
            if line and not line[0].isspace():
                found = GROUP.match(line)
                group = found.group(1) if found else group
    for item in items:
        item["state"] = queue_state(item["text"])
    unmarked = sum(i["state"] == "unmarked" for i in items)
    notes = []
    if unmarked:
        notes.append(
            "%d of %d queue items have no status word (Queued, Done, ...) "
            "and are listed unmarked" % (unmarked, len(items)))
    return {"items": items, "notes": notes}


def collect_milestones(env, state):
    return parse_milestones(read_plan_file(env, "README.md"))


def collect_next(env, state):
    text = read_plan_file(env, "README.md")
    milestones = parse_milestones(text)
    queue = parse_queue(text)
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
              "--since=" + fmt(since), "--format=%h%x09%cI%x09%s")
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
    return {"since": fmt(since), "groups": list(groups.values()),
            "bookkeeping": bookkeeping}


# ---- refresh ---------------------------------------------------------------

# Order matters: later collectors read the sections of earlier ones.
COLLECTORS = [
    ("opencode", collect_opencode, []),
    ("pools", collect_pools, []),
    ("lanes", collect_lanes, []),
    ("foremen", collect_foremen, []),
    ("waiting", collect_waiting, []),
    ("main", collect_main, {}),
    ("ci", collect_ci, {"read_at": None, "runs": []}),
    ("findings", collect_findings, {"open": 0, "by_severity": {}}),
    ("working", collect_working, []),
    ("landed", collect_landed,
     {"since": None, "groups": [], "bookkeeping": {}}),
    ("milestones", collect_milestones, {"rows": [], "notes": []}),
    ("next", collect_next,
     {"milestone": None, "entries": [], "queue": [], "notes": []}),
]


def refresh(env, read_meters=False):
    """Collects every section, writes state.json and returns the state.

    A collector that fails keeps the section's previous value, named in
    `stale`, and adds one line to `errors`; nothing is retried.
    """
    env = dataclasses.replace(env, read_meters=read_meters)
    state = {"generated": env.current_time(), "errors": [], "stale": [],
             "pending": list(PENDING)}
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
            state["errors"].append("%s: %s" % (name, e))
            state["stale"].append(name)
            state[name] = previous.get(name, copy.deepcopy(empty))
    lanes.write_atomic(env.path("state.json"),
                       json.dumps(state, indent=2) + "\n")
    return state


# ---- show ------------------------------------------------------------------


def local(iso_time, tz):
    if not iso_time:
        return "-"
    when = parse_time(iso_time).astimezone(tz)
    return "%s %s" % (when.strftime("%a %m-%d %H:%M"), when.tzname())


def ago(iso_time, now):
    seconds = (now - parse_time(iso_time)).total_seconds()
    if seconds < 90:
        return "just now"
    if seconds < 90 * 60:
        return "%d min ago" % round(seconds / 60)
    if seconds < 48 * 3600:
        return "%d h ago" % round(seconds / 3600)
    return "%d d ago" % round(seconds / 86400)


def age(iso_time, now):
    return "read " + ago(iso_time, now) if iso_time else "never read"


def elapsed_pct(pool, now):
    if not pool.get("window_start") or not pool.get("resets"):
        return None
    start = parse_time(pool["window_start"])
    span = (parse_time(pool["resets"]) - start).total_seconds()
    if span <= 0:
        return None
    return max(0.0, min(100.0, (now - start).total_seconds() / span * 100))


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


def pool_lines(state, now, tz):
    lines = []
    for p in state.get("pools", []):
        used = p.get("used_pct")
        parts = ["%-26s %-8s %-13s" % (p["name"], p["kind"], p["status"])]
        if used is not None:
            parts.append("%s %3d%%" % (
                bar(used, elapsed_pct(p, now)), used))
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


def lane_lines(state, now):
    lines = []
    for lane in state.get("lanes", []):
        bits = ["%-7s %-22s %-24s" % (lane["lane"], lane["step"],
                                      lane["state"])]
        if lane.get("ahead"):
            bits.append("+%d" % lane["ahead"])
        elif lane.get("ahead") is None and lane["state"] != "idle":
            # The clone lacks main's tip, so git cannot count the commits.
            bits.append("ahead ?")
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
            text += ", running %s" % duration(now - parse_time(w["started"]))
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
            bits.append("step %s" % r["step"])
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
    now = parse_time(state["generated"])
    out = ["Mission Control  generated %s" % local(state["generated"], tz)]
    for e in state.get("errors", []):
        out.append("  ! %s" % e)
    out += ["", "== OPS ==", "", "Pools on track" + stale_mark(state, "pools")]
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
    out += ["", "Merged and CI"]
    out += merged_lines(state, now)
    findings = state.get("findings", {})
    out += ["", "Findings" + stale_mark(state, "findings"),
            "  %d open%s" % (findings.get("open", 0), "".join(
                ", %s %d" % kv for kv in sorted(
                    findings.get("by_severity", {}).items())))]
    if state.get("pending"):
        out += ["", "Not collected yet (25.94b): %s"
                % ", ".join(state["pending"])]
    out += ["", "== PRODUCT ==", ""]
    out += product_lines(state, tz)
    return "\n".join(out) + "\n"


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
        out.append("  %-7s %-10s %s" % (w["lane"], w["step"],
                                        w["heading"] or "(no plan heading)"))
        out.append("      %s%s" % (
            w["state"], ", " + ", ".join(w["workers"]) if w["workers"]
            else ""))
    if not state.get("working"):
        out.append("  (no lane has work)")
    upcoming = state.get("next", {})
    out += ["", "Next" + stale_mark(state, "next")]
    if upcoming.get("milestone"):
        out.append("  Milestone %s still has:" % upcoming["milestone"])
        out += ["    - %s" % e[:100] for e in upcoming.get("entries", [])]
    out.append("  Queue (README order, not done):")
    out += ["    %-6s [%s] %s" % (q["id"], q["state"], q["text"][:90])
            for q in upcoming.get("queue", [])]
    out += ["  note: %s" % n for n in upcoming.get("notes", [])]
    landed = state.get("landed", {})
    out += ["", "Landed in the last 7 days" + stale_mark(state, "landed")]
    groups = landed.get("groups", [])
    for g in groups[:LANDED_STEPS_SHOWN]:
        out.append("  %s  %d commit%s, newest %s" % (
            g["step"], len(g["commits"]),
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
    except OSError as e:
        stderr.write("dashboard: refresh: %s\n" % e)
        return 1
    for line in state["errors"]:
        stderr.write(line + "\n")
    return 0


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
