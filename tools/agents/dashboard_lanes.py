#!/usr/bin/env python3
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Keep the lanes table and code size panel of the dashboard current.

Claude Code hooks call this tool with the hook's JSON on stdin; it records
which subagents run on which lane, computes code size (SLOC) over the main
checkout, and writes the dashboard files. Everything is event-driven except the
meter reading, an approved timer exception (docs/rules/process/agent-timers.md):
the Stop hook reads at most hourly and the dashboard refresh timer every 15
minutes. Nothing else polls. See README.md in this directory for the hook
configuration.

    dashboard_lanes.py post-agent      PostToolUse hook, matcher "Agent"
    dashboard_lanes.py post-message    PostToolUse hook, matcher "SendMessage"
    dashboard_lanes.py subagent-stop   SubagentStop hook
    dashboard_lanes.py stop            the main session's Stop hook
    dashboard_lanes.py orchestrator-session SESSION TRANSCRIPT
                                       log the main session's tokens (launched
                                       by stop, detached)
    dashboard_lanes.py show            print the lanes file
    dashboard_lanes.py quota           read usage meters and update quota/budget
    dashboard_lanes.py ci              read the last CI runs into ci.json
    dashboard_lanes.py plan            regenerate plan.json from docs/plan
    dashboard_lanes.py lane-state ...  set or clear lane state override
    dashboard_lanes.py ledger add ...  append row for unhooked agent job
    dashboard_lanes.py ledger set ...  fill outcome fields at merge time
    dashboard_lanes.py ledger backfill-tokens  fill empty tokens
    dashboard_lanes.py ledger restore-missing [--since ISO]  re-add lost rows
    dashboard_lanes.py ledger by-parent [STEP]  own vs delegated tokens
    dashboard_lanes.py clerk-queue add TEXT...  queue a bookkeeping item
    dashboard_lanes.py clerk-queue drain        print the clerk brief, empty it
    dashboard_lanes.py f-number allocate TEXT...  take the next free F number
    dashboard_lanes.py f-number check F<n>  say issued or unissued
    dashboard_lanes.py f-number rows LANE  check the rows LANE adds;
                                         exits 0, 1 or 2
    dashboard_lanes.py console-balance read|audit ARGS...
                                       run console_balance.py's `read` or
                                       `audit`; exits with its code, not 0
    dashboard_lanes.py effort-report --since TIME [--until TIME]
                                       read meter, decision and spend records

State lives in $DCFS_DASHBOARD_DIR (default ~/.cache/dcfs-dashboard):
running.json, finished.json, lanes.json, lane_states.json,
sloc.json, sloc.head, quota.json, quota.read_at, quota.log, budget.json,
ci.json, ci.read_sha, ci.log, plan.json, plan.head, clerk_queue.md,
clerk_brief.last.md, clerk_queue.dispatched, mechanize.nudged,
f_numbers.issued (one F<n> per line, every number f-number allocate handed
out; a number stays taken for good, across drains and clerk runs),
orchestrator_sessions.json, dispatch_ledger.tsv (the dispatch ledger: local
state, never a file of the main checkout, so no tool dirties it) and an
optional config.json with "model" and "effort" for the orchestrator row.
"""

import argparse
import collections
import contextlib
import dataclasses
import datetime
import fcntl
import functools
import glob
import json
import math
import os
import re
import shutil
import subprocess
import sys
import tempfile
import tomllib
import urllib.request
import uuid
import zoneinfo

# python3 -I does not put the script's directory on sys.path.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import admission_reservations  # noqa: E402
import console_balance  # noqa: E402
import followups  # noqa: E402
import main_inbox  # noqa: E402
import priority_class  # noqa: E402
import tell  # noqa: E402

# Lanes live in dircachefs/lanes/lane-N since step 25.88. The dashboard reads
# recorded history, whose prompts still say the old dircachefs-lanes/lane-N,
# so both spellings stay recognised.
LANE_IN_PROMPT = re.compile(r"dircachefs(?:/lanes|-lanes)/lane-(\d+)")
LANE_DIR = re.compile(r"lane-(\d+)$")
EFFORT_SUFFIX = re.compile(r"(.+)-(low|medium|high)$")
FINISHED_KEPT = 50
TEST_FILE = re.compile(r"_test\.(cc|h|py|sh)$")
SLOC_AREAS = ["prod", "test", "model", "tools"]

LEDGER_COLUMNS = [
    "id",
    "dispatched",
    "step",
    "task_class",
    "agent",
    "model",
    "effort",
    "tokens",
    "duration_s",
    "rounds",
    "blockers",
    "shoulds",
    "nits",
    "escapes",
    "verdict",
    "notes",
    "input_tokens",
    "output_tokens",
    "cache_read_tokens",
    "cache_creation_tokens",
]
USAGE_KEYS = [
    ("input_tokens", "input_tokens"),
    ("output_tokens", "output_tokens"),
    ("cache_read_tokens", "cache_read_input_tokens"),
    ("cache_creation_tokens", "cache_creation_input_tokens"),
]
LEDGER_HEADER = "\t".join(LEDGER_COLUMNS) + "\n"

TASK_CLASSES = {
    "dcfs-mechanical": "mechanical",
    "dcfs-implementer": "implementation",
    "dcfs-investigator": "investigation",
    "dcfs-protocol": "protocol",
    "dcfs-reviewer": "review",
    "dcfs-style-reviewer": "style-review",
}

# A chore class and the file in the main checkout that mechanizes it (a skill
# or a script), under the name its plan entry gives. The Stop hook nudges for
# a class only while its file is missing, so a skill that lands, or is
# deleted, changes the nudge with no edit here. A class absent from the map
# (implementation and review) is not a chore without a mechanism. Rows of
# these classes are recorded by hand, with `ledger add task_class=<class>`,
# except the clerk's: see task_class_of.
CHORE_MECHANISMS = {
    "clerk": ".claude/skills/dcfs-clerk-batch/SKILL.md",
    "merge": "tools/agents/merge_lane.py",
    "lane-setup": "tools/agents/setup_lane.py",
    "quota": "tools/agents/quota_reading.py",
}
NUDGED_FILE = "mechanize.nudged"

CLERK_BATCH = 5
CLERK_BRIEF_HEAD = "Bookkeeping clerk batch (orchestrator's queue):"
CLERK_MARKER = "clerk_queue.dispatched"
CLERK_CLOSING = (
    "Edit exactly the files named; commit on main in ~/Sources/dircachefs as "
    "'plan: clerk batch: <short summary>' with your Co-Authored-By trailer; "
    "run bash .github/ci/commit_subjects.sh origin/main..main; report the hash "
    "and gate status."
)


@dataclasses.dataclass
class Env:
    dashboard_dir: str
    lanes_root: str
    agents_dir: str
    proc_root: str
    main_repo: str = ""
    now: object = None
    stderr: object = sys.stderr
    runner: object = None
    launcher: object = None
    environ: dict = dataclasses.field(default_factory=dict)
    projects_dir: str = ""
    # The directory of the pinned Google guides (merge_lane's --pinned-file,
    # Bazel data) that merge_lane hands repo_shape.py; "" when none was given.
    pinned_guides: str = ""
    # Where the coordinators' STATE files live (foreman_session.py); "" when
    # none is to be swept.
    state_dir: str = ""

    @classmethod
    def from_environ(cls, environ):
        home = environ.get("HOME", "/")
        return cls(
            dashboard_dir=environ.get(
                "DCFS_DASHBOARD_DIR",
                os.path.join(home, ".cache", "dcfs-dashboard"),
            ),
            lanes_root=os.path.join(home, "Sources", "dircachefs", "lanes"),
            agents_dir=os.path.join(
                environ.get("CLAUDE_PROJECT_DIR", "."), ".claude", "agents"
            ),
            proc_root="/proc",
            main_repo=environ.get(
                "DCFS_MAIN_REPO",
                environ.get(
                    "DCFS_MAIN_CHECKOUT",
                    os.path.join(home, "Sources", "dircachefs"),
                ),
            ),
            now=lambda: datetime.datetime.now(
                datetime.timezone.utc
            ).strftime("%Y-%m-%dT%H:%M:%SZ"),
            stderr=sys.stderr,
            environ=dict(environ),
            projects_dir=os.path.join(home, ".claude", "projects"),
            state_dir=os.path.join(home, ".cache", "dcfs"),
        )

    def path(self, name):
        return os.path.join(self.dashboard_dir, name)

    def ledger_path(self):
        return self.path("dispatch_ledger.tsv")

    def current_time(self):
        if self.now is not None:
            return self.now() if callable(self.now) else str(self.now)
        return datetime.datetime.now(
            datetime.timezone.utc
        ).strftime("%Y-%m-%dT%H:%M:%SZ")


def read_text(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


def write_atomic(path, text):
    directory = os.path.dirname(path)
    os.makedirs(directory, exist_ok=True)
    fd, tmp = tempfile.mkstemp(dir=directory)
    try:
        with os.fdopen(fd, "w", encoding="utf-8") as f:
            f.write(text)
        os.replace(tmp, path)
    except BaseException:
        if os.path.exists(tmp):
            os.unlink(tmp)
        raise


def classify_file(path):
    """Returns (area, language) or (area, None) if skipped."""
    if path.startswith("dcfs/"):
        if path.startswith("dcfs/testonly/") or TEST_FILE.search(path):
            area = "test"
        else:
            area = "prod"
    elif path.startswith("test/"):
        area = "test"
    elif path.startswith("formal/"):
        area = "model"
    else:
        area = "tools"

    base = os.path.basename(path)
    if path.endswith((".cc", ".h")):
        lang = "C++"
    elif path.endswith(".c"):
        lang = "C"
    elif path.endswith(".sh") or path == "test/qemu/guest/init":
        lang = "shell"
    elif path.endswith(".py"):
        lang = "Python"
    elif (path.endswith(".bzl") or base == "BUILD"
          or base.startswith("BUILD.") or base == "MODULE.bazel"):
        lang = "Starlark"
    elif path.endswith(".tla"):
        lang = "TLA+"
    elif path.endswith(".query"):
        lang = "clang-query"
    else:
        lang = None

    return area, lang


def count_sloc(lines, lang):
    """Counts non-blank, non-comment lines for the given language."""
    if lang in ("C++", "C", "clang-query"):
        line_comment, block_start, block_end = "//", "/*", "*/"
    elif lang == "TLA+":
        line_comment, block_start, block_end = r"\*", "(*", "*)"
    else:
        line_comment, block_start, block_end = "#", None, None

    in_block = False
    count = 0
    for line in lines:
        s = line.strip()
        if not s:
            continue
        if in_block:
            if block_end and block_end in s:
                in_block = False
            continue
        if block_start and s.startswith(block_start):
            if not block_end or block_end not in s:
                in_block = True
            continue
        if s.startswith(line_comment):
            continue
        count += 1
    return count


def git_rev_parse(env, ref):
    """The commit hex of ref in main_repo, or None."""
    try:
        res = subprocess.run(
            ["git", "rev-parse", ref],
            cwd=env.main_repo,
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
            text=True,
            check=True,
        )
        return res.stdout.strip()
    except (OSError, subprocess.CalledProcessError):
        return None


def git_ls_files(repo_dir):
    res = subprocess.run(
        ["git", "ls-files", "-z"],
        cwd=repo_dir,
        stdout=subprocess.PIPE,
        check=True,
    )
    return [f for f in res.stdout.decode("utf-8").split("\0") if f]


def compute_sloc_rows(main_repo):
    """Computes code size rows {"area", "language", "sloc"}."""
    counts = {}
    area_totals = {area: 0 for area in SLOC_AREAS}
    for path in git_ls_files(main_repo):
        area, lang = classify_file(path)
        if not lang:
            continue
        full_path = os.path.join(main_repo, path)
        try:
            with open(full_path, encoding="utf-8", errors="replace") as f:
                lines = f.read().splitlines()
        except OSError:
            continue
        c = count_sloc(lines, lang)
        counts[(area, lang)] = counts.get((area, lang), 0) + c
        area_totals[area] += c

    rows = []
    for area in SLOC_AREAS:
        area_langs = [
            (lang, c)
            for (a, lang), c in counts.items()
            if a == area and c > 0
        ]
        area_langs.sort(key=lambda item: (-item[1], item[0]))
        for lang, c in area_langs:
            rows.append({"area": area, "language": lang, "sloc": c})

    for area in SLOC_AREAS:
        rows.append({
            "area": area,
            "language": "all",
            "sloc": area_totals[area],
        })
    return rows


def regenerate_sloc(env):
    """Regenerates sloc.json if main HEAD changed."""
    head = git_rev_parse(env, "HEAD")
    recorded_head = None
    if os.path.exists(env.path("sloc.head")):
        recorded_head = read_text(env.path("sloc.head")).strip()

    if head is not None and (
        head != recorded_head or not os.path.exists(env.path("sloc.json"))
    ):
        rows = compute_sloc_rows(env.main_repo)
        text = json.dumps(rows, indent=2) + "\n"
        write_atomic(env.path("sloc.json"), text)
        write_atomic(env.path("sloc.head"), head + "\n")


MONTHS = {
    "jan": 1, "feb": 2, "mar": 3, "apr": 4, "may": 5, "jun": 6,
    "jul": 7, "aug": 8, "sep": 9, "oct": 10, "nov": 11, "dec": 12,
}
RESET_TIME_RE = re.compile(
    r"^(?:(?P<month>[A-Za-z]{3})\s*(?P<day>\d{1,2})\s*,?\s*)?"
    r"(?P<hour>\d{1,2})(?::(?P<minute>\d{2}))?\s*(?P<ampm>am|pm)$",
    re.IGNORECASE,
)
# The rows of quota.json in order, each with the meter that reads it, as a
# pool of pools.toml names it in `meter`.
ROW_METERS = {
    "Claude session": "claude_usage",
    "Claude week": "claude_usage",
    "Gemini week": "agy",
    "Gemini five-hour": "agy",
    "agy Claude/GPT week": "agy",
    "agy Claude/GPT five-hour": "agy",
    "ChatGPT Plus five-hour": "codex",
    "ChatGPT Plus week": "codex",
    "OpenCode Go five-hour": "opencode_go",
    "OpenCode Go week": "opencode_go",
    "OpenCode Go month": "opencode_go",
    "Cloudflare Workers AI daily": "cloudflare",
    "Ollama Pro month": "ollama",
    "Anthropic API credit": "console_balance",
}
POOL_ORDER = list(ROW_METERS)


POOLS_SEED = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                          "config", "pools.toml")


def configured_meters(env):
    """The meters a pool of the merged pools.toml names (F1234):
    configured_pools' first."""
    return configured_pools(env)[0]


# The login of a Claude meter read that names none: its caller's.
INHERITED_LOGIN = None


def claude_logins(env):
    """The Claude logins the quota read reads, each with the rows its
    panel fills: [(config_dir, {panel row: quota.json row})] (F1295).

    A `claude_usage` pool that names a `config_dir` is read under that
    login, and its panel row (`panel`, else its `reading`) is written as
    its `reading`: two subscriptions are two panels with the same row
    names. When no pool names a login, one read under the caller's fills
    CLAUDE_WINDOWS, as before."""
    logins = {}
    for pool in configured_pools(env)[1]:
        if (pool.get("meter") == "claude_usage" and pool.get("config_dir")
                and pool.get("reading")):
            logins.setdefault(pool["config_dir"], {})[
                pool.get("panel", pool["reading"])] = pool["reading"]
    return sorted(logins.items()) or [
        (INHERITED_LOGIN, {name: name for name in CLAUDE_WINDOWS})]


def configured_pools(env):
    """(meters, pools) of the merged pools.toml: the set of the pools'
    `meter` values and the pools' tables (F1234).

    The pools are those of $DCFS_POOLS, or else of
    ~/.config/dcfs/pools.toml, over the seed's,
    tools/agents/config/pools.toml, found as dashboard.load_pools finds
    them: the home is $HOME, else the user's, and only the default file may
    be missing, compared as a normalized path (model_chain.load_config). As
    model_chain.merge_config replaces a list, a file that has `pool` tables
    has all the pools. (Importing model_chain here would make every module
    it loads one of land.py's.)

    Returns:
      The set of the pools' `meter` values, or None, said on stderr, when
      the pools cannot be read: then every meter runs, as before F1234, so
      a broken pools.toml stops no reading. Cannot be read means a file
      that cannot be opened (OSError), is no TOML (TOMLDecodeError, a
      ValueError), or has a `pool` that is no list of tables (TypeError
      iterating it or hashing a meter, AttributeError on a pool that is no
      table).
    """
    home = env.environ.get("HOME") or os.path.expanduser("~")
    default = os.path.join(home, ".config", "dcfs", "pools.toml")
    path = env.environ.get("DCFS_POOLS", default)
    try:
        with open(POOLS_SEED, "rb") as f:
            raw = tomllib.load(f)
        try:
            with open(path, "rb") as f:
                local = tomllib.load(f)
        except FileNotFoundError:
            if os.path.normpath(path) != os.path.normpath(default):
                raise
            local = {}
        pools = local["pool"] if "pool" in local else raw.get("pool", [])
        return {pool.get("meter") for pool in pools}, pools
    except (OSError, ValueError, AttributeError, TypeError) as e:
        env.stderr.write("dashboard_lanes: cannot read the pools (%s): "
                         "every meter runs\n" % e)
        return None, []


def runs_meter(meters, meter):
    """Whether `meter` runs, of configured_meters' `meters`."""
    return meters is None or meter in meters


def meter_reads(env, runner):
    """The quota read's meters and its reader of one meter (F1234).

    Returns:
      (meters, read): configured_meters' `meters`, and read(meter, reader),
      the text `reader` reads with `runner` when `meter` runs, else None.
    """
    meters = configured_meters(env)

    def read(meter, reader):
        return reader(env, runner) if runs_meter(meters, meter) else None
    return meters, read


def parse_iso_datetime(t):
    if t.endswith("Z"):
        t = t[:-1] + "+00:00"
    return datetime.datetime.fromisoformat(t)


def get_current_datetime(env):
    return parse_iso_datetime(env.current_time())


def get_now_timestamp(env):
    return get_current_datetime(env).timestamp()


def local_timezone(env=None):
    return datetime.datetime.now().astimezone().tzinfo


# The /usage panel's longest window: its "Current week" meter resets every
# seven days (docs/plan/notes/f1149-stale-panel.md).
WEEK = datetime.timedelta(days=7)


class StalePanel(ValueError):
    """The panel shows a reset that has passed: a window that ended."""


def utc_stamp(when):
    """`when` as the UTC text a quota row holds."""
    return when.astimezone(datetime.timezone.utc).strftime(
        "%Y-%m-%dT%H:%M:%SZ"
    )


def reset_clock(m):
    """The 24-hour (hour, minute) of the reset time matched as `m`."""
    hour = int(m.group("hour"))
    minute = int(m.group("minute") or 0)
    ampm = m.group("ampm").lower()
    if ampm == "pm" and hour < 12:
        hour += 12
    elif ampm == "am" and hour == 12:
        hour = 0
    return hour, minute


def dated_candidates(m, raw_time, tz, now_local, env):
    """The times a dated reset `raw_time` (matched as `m`) may name.

    A date has no year, so they are last, this and next year's in `tz`.
    None if there is none, said on stderr.
    """
    month_name = m.group("month").lower()[:3]
    if month_name not in MONTHS:
        env.stderr.write(
            "dashboard_lanes: unparseable month in reset time: %r\n"
            % raw_time
        )
        return None
    month, day = MONTHS[month_name], int(m.group("day"))
    hour, minute = reset_clock(m)
    candidates, errors = [], []
    for year in (now_local.year - 1, now_local.year, now_local.year + 1):
        try:
            candidates.append(datetime.datetime(
                year, month, day, hour, minute, tzinfo=tz))
        except ValueError as e:
            errors.append(e)
    if not candidates:
        env.stderr.write(
            "dashboard_lanes: invalid date in reset time %r: %s\n"
            % (raw_time, errors[0])
        )
        return None
    return candidates


def undated_reset(m, raw_time, tz, now_local, env):
    """The time an undated reset `raw_time` (matched as `m`) names.

    Today's, or tomorrow's when today's is before now; one at now stays
    today's: its window has ended, and window_open drops the row. None if
    it is no time, said on stderr.
    """
    hour, minute = reset_clock(m)
    try:
        today = datetime.datetime(
            now_local.year, now_local.month, now_local.day, hour, minute,
            tzinfo=tz
        )
    except ValueError as e:
        env.stderr.write(
            "dashboard_lanes: invalid date in reset time %r: %s\n"
            % (raw_time, e)
        )
        return None
    if today < now_local:
        return today + datetime.timedelta(days=1)
    return today


def pick_reset(candidates, raw_time, now_local, env):
    """The dated `candidates`' reset after now and at most a WEEK ahead.

    One at or before now and less than a WEEK ago raises StalePanel; with
    neither, None, said on stderr.
    """
    ahead = [c for c in candidates if now_local < c <= now_local + WEEK]
    if ahead:
        return utc_stamp(min(ahead))
    if any(now_local - WEEK < c <= now_local for c in candidates):
        raise StalePanel(
            "stale panel: reset %r has passed at %s: the panel still "
            "shows the window that ended" % (raw_time, env.current_time())
        )
    env.stderr.write(
        "dashboard_lanes: reset time %r is not within a week of %s\n"
        % (raw_time, env.current_time())
    )
    return None


def resolve_claude_reset(raw_time, tz_str, env):
    """The UTC time of the panel's reset `raw_time`, None if unreadable.

    An unreadable reset is said on stderr and gives None; a stale one
    raises StalePanel, so the caller can keep the pool's previous row. A
    dated reset is the one after now and at most a WEEK, the panel's
    longest window, ahead; one at or before now and less than a WEEK ago
    is stale: the panel still shows the week that ended
    (docs/plan/notes/f1149-stale-panel.md). A date has no year, so a Dec
    28 reading of "Jan 3" is next year's. A time without a date is
    today's or tomorrow's (undated_reset), never stale.
    """
    if not tz_str:
        env.stderr.write(
            "dashboard_lanes: missing timezone in reset time %r\n" % raw_time
        )
        return None
    try:
        tz = zoneinfo.ZoneInfo(tz_str.strip())
    except (zoneinfo.ZoneInfoNotFoundError, KeyError, ValueError) as e:
        env.stderr.write(
            "dashboard_lanes: unknown timezone %r: %s\n" % (tz_str, e)
        )
        return None
    now_local = get_current_datetime(env).astimezone(tz)
    m = RESET_TIME_RE.match(raw_time.strip())
    if not m:
        env.stderr.write(
            "dashboard_lanes: unparseable reset time: %r\n" % raw_time
        )
        return None
    if not m.group("month"):
        when = undated_reset(m, raw_time, tz, now_local, env)
        return None if when is None else utc_stamp(when)
    candidates = dated_candidates(m, raw_time, tz, now_local, env)
    if candidates is None:
        return None
    return pick_reset(candidates, raw_time, now_local, env)


def parse_claude_usage(text, env=None, stale=None):
    """Parses the /usage panel `text` into its rows.

    A pool whose panel is stale (StalePanel) has no row; it is said on
    stderr and appended to `stale` when given.
    """
    if env is None:
        env = Env.from_environ(os.environ)
    rows = []
    current_pool = None
    used_pct = None
    for line in text.splitlines():
        line_clean = line.strip()
        lower = line_clean.lower()
        if "current" in lower and "session" in lower:
            current_pool = "Claude session"
            used_pct = None
        elif "current" in lower and "week" in lower:
            # The panel also draws per-model weeks, "Current week (Fable)",
            # whose own 0% would overwrite the all-models figure.
            all_models = "allmodels" in lower.replace(" ", "")
            current_pool = "Claude week" if all_models else None
            used_pct = None
        pct_match = re.search(r"(\d+)%\s*used", line_clean)
        if pct_match and current_pool:
            used_pct = int(pct_match.group(1))
        reset_match = re.search(
            r"Resets\s*([A-Za-z0-9,:\s]+?)(?:\s*\(([^)]+)\))?$", line_clean
        )
        if reset_match and current_pool and used_pct is not None:
            raw_time = reset_match.group(1).strip()
            tz_str = reset_match.group(2)
            try:
                resets = resolve_claude_reset(raw_time, tz_str, env)
            except StalePanel as e:
                env.stderr.write("dashboard_lanes: %s %d%% refused: %s\n"
                                 % (current_pool, used_pct, e))
                if stale is not None:
                    stale.append(current_pool)
                resets = None
            if resets is not None:
                rows.append({
                    "pool": current_pool,
                    "used_pct": used_pct,
                    "resets": resets,
                })
            current_pool = None
            used_pct = None
    return rows


def agy_pool(model_group, limit_name):
    """The pool name of one agy panel row, None for a row we do not track."""
    if "Gemini Models" in model_group:
        kind = {"Weekly": "week", "Five Hour": "five-hour"}
        for word, suffix in kind.items():
            if word in limit_name:
                return "Gemini %s" % suffix
    elif "Claude and GPT" in model_group:
        if "Weekly" in limit_name:
            return "agy Claude/GPT week"
        if "Five Hour" in limit_name:
            return "agy Claude/GPT five-hour"
    return None


def parse_agy_disabled(text):
    """The pools whose agy window the panel says is disabled (no limit)."""
    pools = []
    for line in text.splitlines():
        parts = [p.strip() for p in line.split("\t")]
        if len(parts) >= 3 and "disabled" in parts[2].lower():
            pool = agy_pool(parts[0], parts[1])
            if pool:
                pools.append(pool)
    return pools


def parse_agy_usage(text):
    rows = []
    for line in text.splitlines():
        if not line.strip() or "disabled" in line.lower():
            continue
        parts = [p.strip() for p in line.split("\t")]
        if len(parts) < 4:
            continue
        model_group, limit_name, pct_str, resets = parts[:4]
        m = re.search(r"(\d+)%", pct_str)
        pool = agy_pool(model_group, limit_name)
        if m and pool:
            rows.append({
                "pool": pool,
                "used_pct": 100 - int(m.group(1)),
                "resets": resets,
            })
    return rows


def parse_codex_usage(text):
    """The ChatGPT Plus rows of codex_meter.py's --json object.

    The windows are keyed by name, five-hour first (codex_meter's
    WINDOWS order); a window the response lacks is a KeyError, a
    malformed structure (null windows or used_percent) a TypeError.
    """
    status = json.loads(text)
    rows = []
    for name in ("primary", "secondary"):
        window = status["windows"][name]
        rows.append({
            "pool": "ChatGPT Plus %s" % window["label"],
            "used_pct": float(window["used_percent"]),
            "resets": window["resets_at"],
        })
    return rows


# One window line of opencode_go.py: its label, percent used and a reset, or
# "not started" (a five-hour window that has not begun).
GO_WINDOW_RE = re.compile(
    r"^(\S+)\s+(\d+\.\d)% used\s+(?:resets (\S+)|not started)$")


def parse_go_usage(text):
    """The OpenCode Go rows of opencode_go.py's window lines.

    opencode_go has no --json flag; its text is the windows. A window
    that has not started has no reset (resets None). A panel with no
    window line at all (empty, or a changed format) raises ValueError
    rather than returning no rows: a meter that exits 0 must not drop
    its rows silently, so the caller notes it.
    """
    rows = []
    for line in text.splitlines():
        m = GO_WINDOW_RE.match(line)
        if not m:
            continue
        rows.append({
            "pool": "OpenCode Go %s" % m.group(1),
            "used_pct": float(m.group(2)),
            "resets": m.group(3),
        })
    if not rows:
        raise ValueError("no window lines")
    return rows


# The one line cloudflare_meter.py prints: the window's label, percent used
# and reset.
CLOUDFLARE_LINE_RE = re.compile(r"^daily\s+(\d+\.\d)% used\s+resets (\S+)$")


def parse_cloudflare_usage(text):
    """The one Workers AI row of cloudflare_meter.py's line.

    Text that is not exactly that line raises ValueError, as parse_go_usage
    does: a meter that exits 0 must not drop its row silently, so the caller
    notes it.
    """
    lines = text.splitlines()
    m = CLOUDFLARE_LINE_RE.match(lines[0]) if len(lines) == 1 else None
    if not m:
        raise ValueError("not a cloudflare_meter line")
    return [{
        "pool": "Cloudflare Workers AI daily",
        "used_pct": float(m.group(1)),
        "resets": m.group(2),
    }]


# The one line ollama_meter.py prints: the window's label, percent used and
# reset.
OLLAMA_LINE_RE = re.compile(r"^month\s+(\d+\.\d)% used\s+resets (\S+)$")


def parse_ollama_usage(text):
    """The one Ollama Pro row of ollama_meter.py's line.

    Text that is not exactly that line raises ValueError, as
    parse_cloudflare_usage does.
    """
    lines = text.splitlines()
    m = OLLAMA_LINE_RE.match(lines[0]) if len(lines) == 1 else None
    if not m:
        raise ValueError("not an ollama_meter line")
    return [{
        "pool": "Ollama Pro month",
        "used_pct": float(m.group(1)),
        "resets": m.group(2),
    }]


# The three lines console_balance.py prints: the month line (the promotional
# credit's percent used and its expiry), the amounts, and the window. The
# window is where the credit's own grant began and expires, so the pool's
# length is the Console's, not a configured one.
CONSOLE_MONTH_RE = re.compile(r"^month\s+(\d+\.\d)% used\s+resets (\S+)$")
CONSOLE_WINDOW_RE = re.compile(r"^window (\S+) to (\S+?)(?:;.*)?$")


def parse_console_balance(text):
    """The Anthropic API credit row of console_balance.py's lines.

    Text that is not those three lines, or whose window does not end where
    the month line says, raises ValueError, as parse_ollama_usage does.
    """
    lines = text.splitlines()
    if len(lines) != 3:
        raise ValueError("not console_balance lines")
    month = CONSOLE_MONTH_RE.match(lines[0])
    window = CONSOLE_WINDOW_RE.match(lines[2])
    if (not month or not lines[1].startswith("promotional ") or not window
            or window.group(2) != month.group(2)):
        raise ValueError("not console_balance lines")
    return [{
        "pool": "Anthropic API credit",
        "used_pct": float(month.group(1)),
        "resets": month.group(2),
        "starts": window.group(1),
    }]


def run_meter(cmd, runner, env, **kwargs):
    cmd_name = " ".join(cmd)
    try:
        res = runner(cmd, **kwargs)
        if isinstance(res, subprocess.CompletedProcess):
            if res.returncode == 0:
                return res.stdout
            err = (res.stderr or "").strip()
            env.stderr.write(
                "dashboard_lanes: %s exited %d: %s\n"
                % (cmd_name, res.returncode, err)
            )
            return None
        return res
    except subprocess.CalledProcessError as e:
        err = (
            (e.stderr or "").strip()
            if hasattr(e, "stderr") and e.stderr
            else str(e)
        )
        env.stderr.write(
            "dashboard_lanes: %s exited %d: %s\n"
            % (cmd_name, e.returncode, err)
        )
        return None
    except subprocess.TimeoutExpired as e:
        env.stderr.write(
            "dashboard_lanes: %s timed out after %ss\n"
            % (cmd_name, e.timeout)
        )
        return None
    except OSError as e:
        env.stderr.write(
            "dashboard_lanes: %s failed: %s\n"
            % (cmd_name, e)
        )
        return None


def week_window(when, resets):
    """Index of the weekly meter window containing the time `when`; 0 ends
    at `resets`.

    A window is [resets - 7 days, resets), stepped back from `resets`.
    """
    diff = parse_iso_datetime(resets) - when
    # Ceiling by negation: resets - 7 days belongs to window 0, and resets
    # itself starts the next window.
    return -((-diff) // WEEK) - 1


def row_window(row, resets):
    """The row's window; None if its `when` is missing or not aware.

    Budget plan rows are hand-written, so a bad `when` is reachable.
    """
    try:
        return week_window(parse_iso_datetime(row["when"]), resets)
    except (KeyError, ValueError, TypeError, AttributeError):
        return None


def window_peak(budget, resets, window, since=None):
    """The highest actual in `window`, at or after `since` when given (the
    last recorded reset); None if there is none."""
    peaks = [
        r["actual"] for r in budget
        if r.get("actual") is not None and row_window(r, resets) == window
        and (since is None or parse_iso_datetime(r["when"]) >= since)
    ]
    return max(peaks, default=None)


# The recorded resets of a meter (F1057): a reset token zeroes a week
# without moving its reset time, so only a record says a fall is real.
# A list of {pool, at, by, why}, written by `meter-reset`.
METER_RESETS = "meter_resets.json"


def recorded_resets(env, pool):
    """The times a reset of `pool` was recorded; None if the record is
    unreadable, which excuses no fall but must not make the caller
    delete rows for good. Each problem is said on stderr."""
    path = env.path(METER_RESETS)
    try:
        events = load_json(path, [])
        if not isinstance(events, list):
            raise ValueError("not a list")
    except (OSError, ValueError) as e:
        env.stderr.write("dashboard_lanes: unreadable %s (%r): no recorded "
                         "reset excuses a fall\n" % (path, e))
        return None
    times = []
    for index, event in enumerate(events):
        if isinstance(event, dict) and event.get("pool") != pool:
            continue
        try:
            if not isinstance(event, dict):
                raise ValueError("not an object")
            at = parse_iso_datetime(event["at"])
            if at.tzinfo is None:
                raise ValueError("%r has no time zone" % event["at"])
        except (KeyError, TypeError, ValueError, AttributeError) as e:
            env.stderr.write("dashboard_lanes: skipped %s entry %d: %r\n"
                             % (METER_RESETS, index, e))
            continue
        times.append(at)
    return times


def last_reset(reset_times, resets, window, before):
    """The last recorded reset in `window` at or before `before`, or None."""
    found = [at for at in reset_times
             if at <= parse_iso_datetime(before)
             and week_window(at, resets) == window]
    return max(found, default=None)


def meter_reset(env, args):
    """Records that a pool's meter was reset now, by whom and why: for a
    reset the meter's reset time does not show (a reset token, F1057)."""
    if len(args) < 3:
        raise ValueError("usage: meter-reset POOL BY WHY...")
    if args[0] not in POOL_ORDER:
        raise ValueError("meter-reset: unknown pool %r; the pools are %s"
                         % (args[0], ", ".join(POOL_ORDER)))
    path = env.path(METER_RESETS)
    # Not written over: that would lose the entries it holds.
    try:
        events = load_json(path, [])
    except ValueError as e:
        raise ValueError("%s is unreadable, repair it by hand: %s"
                         % (path, e)) from e
    if not isinstance(events, list):
        raise ValueError("%s is not a list" % path)
    event = {"pool": args[0], "at": env.current_time(), "by": args[1],
             "why": " ".join(args[2:])}
    events.append(event)
    write_atomic(path, json.dumps(events, indent=1) + "\n")
    return "recorded a reset of %s at %s\n" % (event["pool"], event["at"])


# Russ saw 1-point agy falls on 2026-10-24 (56 -> 55, 63 -> 62) and
# requested 2 points of tolerance while still refusing larger misreads.
WEEK_FALL_TOLERANCE = 2


def drop_regressions(budget, resets, env, reset_times):
    """Drops falls beyond the tolerance in the same weekly window, measured
    from the last recorded reset before each row. Unreadable resets
    (`reset_times` None) drop nothing: without the record a row after a
    reset looks like a regression, and a dropped row is gone for good."""
    if reset_times is None:
        return budget
    kept = []
    for row in budget:
        actual = row.get("actual")
        window = row_window(row, resets)
        if actual is not None and window is not None:
            since = last_reset(reset_times, resets, window, row["when"])
            peak = window_peak(kept, resets, window, since)
            if peak is not None and peak - actual > WEEK_FALL_TOLERANCE:
                env.stderr.write(
                    "dashboard_lanes: dropped Claude week %d%% at %s: "
                    "lower than %d%% earlier in its window\n"
                    % (actual, row["when"], peak)
                )
                continue
        kept.append(row)
    return kept


def week_reading_ok(budget, reading, env, pool, reset_times):
    """Refuses large falls; notes accepted small falls from the window peak.
    The peak counts only readings since the pool's last recorded reset
    (`reset_times`, recorded_resets'; None, unreadable, excuses no fall)."""
    if reset_times is None:
        reset_times = []
    now = env.current_time()
    window = week_window(parse_iso_datetime(now), reading["resets"])
    since = last_reset(reset_times, reading["resets"], window, now)
    peak = window_peak(budget, reading["resets"], window, since)
    if peak is None or reading["used_pct"] >= peak:
        return True
    fall = peak - reading["used_pct"]
    if fall <= WEEK_FALL_TOLERANCE:
        env.stderr.write(
            "dashboard_lanes: note: %s fell by %g points from %g%% to %g%% "
            "before its reset at %s\n"
            % (pool, fall, peak, reading["used_pct"], reading["resets"])
        )
        return True
    env.stderr.write(
        "dashboard_lanes: refused %s %g%%: lower than %g%% already "
        "recorded before its reset at %s\n"
        % (pool, reading["used_pct"], peak, reading["resets"])
    )
    return False


def read_claude_meter(env, runner, login=INHERITED_LOGIN):
    """The text of Claude's /usage panel; None if it could not be read.

    `login` is the configuration directory of the login to read (F1295),
    else the caller's. The default login, ~/.claude, is read with no
    CLAUDE_CONFIG_DIR: naming it would move the CLI's own .claude.json.
    A named login's CLI runs in the main checkout, which russ trusts
    under every login; HOME he may not."""
    cmd = ["python3", "-I", "tools/agents/claude_usage.py"]
    if login is not INHERITED_LOGIN:
        home = env.environ.get("HOME") or os.path.expanduser("~")
        path = os.path.normpath(
            home + login[1:] if login.startswith("~") else login)
        child = {name: value for name, value in os.environ.items()
                 if name != "CLAUDE_CONFIG_DIR"}
        if path != os.path.normpath(os.path.join(home, ".claude")):
            child["CLAUDE_CONFIG_DIR"] = path
        # run_meter's own `env` is the dashboard's, not the child's.
        runner = functools.partial(runner, env=child)
        cmd += ["--cwd", env.main_repo]
    return run_meter(
        cmd,
        runner,
        env,
        cwd=env.main_repo,
        # Bounds the child process, which cannot say it is stuck: a
        # bound on waiting, not a measurement; russ approved
        # 2026-11-05 (F485: one timeout per external call, no retry).
        timeout=90,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )


def read_agy_meter(env, runner):
    """The text of agy's /usage; None if it could not be read."""
    return run_meter(
        ["agy", "-p", "/usage"],
        runner,
        env,
        # Bounds the child process, which cannot say it is stuck: a
        # bound on waiting, not a measurement; russ approved
        # 2026-11-05 (F485: one timeout per external call, no retry).
        timeout=120,
        # The prompt is the -p argument (agy --help); an open stdin can hang.
        stdin=subprocess.DEVNULL,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )


def read_codex_meter(env, runner):
    """The JSON of codex_meter.py's ChatGPT Plus status; None if failed.

    The meter's stderr names the status or the transport's reason, never
    the request: it holds the token (codex_meter's fetch_status), so the
    one-line note run_meter prints from it is safe.
    """
    return run_meter(
        ["python3", "-I", "tools/agents/codex_meter.py", "--json"],
        runner,
        env,
        cwd=env.main_repo,
        # Bounds the child process, which cannot say it is stuck: a
        # bound on waiting, not a measurement; russ approved
        # 2026-11-05 (F485: one timeout per external call, no retry).
        timeout=90,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )


def read_go_meter(env, runner):
    """The text of opencode_go.py's windows; None if it could not be read.

    opencode_go has no --json flag; its text is the windows. Its stderr
    names the status or the transport's reason, never the request: it
    holds the token, so the one-line note run_meter prints from it is
    safe.
    """
    return run_meter(
        ["python3", "-I", "tools/agents/opencode_go.py"],
        runner,
        env,
        cwd=env.main_repo,
        # Bounds the child process, which cannot say it is stuck: a
        # bound on waiting, not a measurement; russ approved
        # 2026-11-05 (F485: one timeout per external call, no retry).
        timeout=90,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )


def read_cloudflare_meter(env, runner):
    """The text of cloudflare_meter.py's line; None if it could not be read.

    Its stderr names the failure, never the token (the module never prints
    it), so the one-line note run_meter prints from it is safe.
    """
    return run_meter(
        ["python3", "-I", "tools/agents/cloudflare_meter.py"],
        runner,
        env,
        cwd=env.main_repo,
        # Bounds the child process, which cannot say it is stuck: a
        # bound on waiting, not a measurement; russ approved
        # 2026-11-05 (F485: one timeout per external call, no retry).
        timeout=90,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )


def read_ollama_meter(env, runner):
    """The text of ollama_meter.py's line; None if it could not be read.

    Its stderr names the failure, never the key (the module never prints
    it), so the one-line note run_meter prints from it is safe.
    """
    return run_meter(
        ["python3", "-I", "tools/agents/ollama_meter.py"],
        runner,
        env,
        cwd=env.main_repo,
        # Bounds the child process, which cannot say it is stuck
        # (docs/rules/style/no-timers.md, rule-no-timers), and caps a
        # reply that trickles. Above the meter's own 15 s request
        # bound (ollama_meter.TIMEOUT_S, tested), so a stalled read
        # reports the meter's own failure first. The 90 s is a bound on
        # waiting, not a measurement; russ approved 2026-11-05 (F485:
        # one timeout per external call, no retry).
        timeout=90,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )


def read_console_balance(env, runner):
    """The text of console_balance.py's lines; None if it could not be read.

    --record also writes the credit's window beside the API credit ledger
    and lets the reading lower what the ledger believes is left. Its
    stderr names the failure (SESSION EXPIRED when russ's cookies no longer
    work), never a cookie.
    """
    return run_meter(
        ["python3", "-I", "tools/agents/console_balance.py", "read",
         "--record"],
        runner,
        env,
        cwd=env.main_repo,
        # Bounds the child process, which cannot say it is stuck
        # (docs/rules/style/no-timers.md, rule-no-timers). Above the
        # meter's own 15 s request bound (console_balance.TIMEOUT_S,
        # tested). The 90 s is a bound on waiting, not a measurement; it is
        # the literal of the other meters (russ approved 2026-11-05, F485:
        # one timeout per external call, no retry).
        timeout=90,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )


# The windows each of these meters reads. A window the meter stopped
# reporting while it reads others is gone (F966: Claude Code's five-hour
# window), so its kept row is dropped.
CLAUDE_WINDOWS = ("Claude session", "Claude week")
AGY_WINDOWS = ("Gemini week", "Gemini five-hour", "agy Claude/GPT week",
               "agy Claude/GPT five-hour")


def drop_unreported(by_pool, windows, reported):
    """Drops from `by_pool` each of the meter's `windows` not reported.

    `reported` holds the pool names the meter showed. When it names none,
    a meter that read nothing (a failed or changed panel) keeps its rows.
    """
    names = set(reported)
    if names:
        for name in windows:
            if name not in names:
                by_pool.pop(name, None)


def window_open(pool, row, now_dt, env):
    """Whether quota row `row` of `pool` may still describe its window.

    A row whose reset is None, a window not begun (parse_go_usage), is
    kept. A reset at or before `now_dt` ended the window. Any other reset
    that cannot be read ("", 0, "soon") cannot show the window open, so
    its row is dropped as an ended one, with a line on stderr; a reset
    without an offset is UTC.
    """
    resets = row.get("resets")
    if resets is None:
        return True
    try:
        when = parse_iso_datetime(resets)
    except (TypeError, ValueError, AttributeError):
        env.stderr.write("dashboard_lanes: %s: unreadable reset %r: "
                         "row dropped\n" % (pool, resets))
        return False
    if when.tzinfo is None:
        when = when.replace(tzinfo=datetime.timezone.utc)
    return when > now_dt


def quota(env):
    runner = getattr(env, "runner", None) or subprocess.run
    meters, read = meter_reads(env, runner)
    claude_outs = [
        (rows_of, read("claude_usage", lambda env, runner, login=login:
                       read_claude_meter(env, runner, login)))
        for login, rows_of in claude_logins(env)]
    claude_rows = {row for rows_of, _ in claude_outs
                   for row in rows_of.values()}
    agy_out = read("agy", read_agy_meter)
    codex_out = read("codex", read_codex_meter)
    go_out = read("opencode_go", read_go_meter)
    cloudflare_out = read("cloudflare", read_cloudflare_meter)
    ollama_out = read("ollama", read_ollama_meter)
    console_out = read("console_balance", read_console_balance)

    existing = load_json(env.path("quota.json"), [])
    # A row that is not an object is no reading: dropped, not kept; so is
    # a row of a meter no pool names.
    by_pool = {r["pool"]: r for r in existing
               if isinstance(r, dict) and "pool" in r
               and (r["pool"] in POOL_ORDER or r["pool"] in claude_rows)
               and runs_meter(meters, ROW_METERS.get(r["pool"],
                                                     "claude_usage"))}
    kept_week = by_pool.get("Claude week")
    if kept_week is not None and "read_at" not in kept_week:
        # Written before rows said when they were read: the file's time
        # is, until this run rewrites it.
        kept_week["read_at"] = datetime.datetime.fromtimestamp(
            os.path.getmtime(env.path("quota.json")), datetime.timezone.utc
        ).strftime("%Y-%m-%dT%H:%M:%SZ")

    # Loaded before the quota.json write: a refused week reading must leave
    # the previous week row in quota.json, so the check needs the history.
    budget = load_json(env.path("budget.json"), [])
    refused = False
    claude_parsed = False
    for rows_of, claude_out in claude_outs:
        if claude_out is None:
            continue
        reset_times = recorded_resets(env, "Claude week")
        try:
            stale = []
            rows = parse_claude_usage(claude_out, env, stale=stale)
            # The login's panel rows under the names its pools give them.
            rows = [dict(r, pool=rows_of[r["pool"]]) for r in rows
                    if r["pool"] in rows_of]
            stale = [rows_of[name] for name in stale if name in rows_of]
            # A stale panel showed its pool, so its row is not dropped as
            # unreported; window_open still drops it once its reset passed.
            drop_unreported(by_pool, tuple(rows_of.values()),
                            [r["pool"] for r in rows] + stale)
            for r in rows:
                if r["pool"] == "Claude week":
                    budget = drop_regressions(budget, r["resets"], env,
                                              reset_times)
                    if not week_reading_ok(budget, r, env, r["pool"],
                                           reset_times):
                        refused = True
                        continue
                    # The pools date the row by this, not by quota.json's
                    # modification time, which a kept row also gets.
                    r["read_at"] = env.current_time()
                by_pool[r["pool"]] = r
                if r["pool"] == "Claude week":
                    claude_parsed = True
        except (ValueError, KeyError, IndexError) as e:
            env.stderr.write("dashboard_lanes: parse claude: %r\n" % e)

    if agy_out is not None:
        try:
            rows = parse_agy_usage(agy_out)
            drop_unreported(by_pool, AGY_WINDOWS,
                            [r["pool"] for r in rows])
            for r in rows:
                by_pool[r["pool"]] = r
        except (ValueError, KeyError, IndexError) as e:
            env.stderr.write("dashboard_lanes: parse agy: %r\n" % e)

    if codex_out is not None:
        try:
            for r in parse_codex_usage(codex_out):
                by_pool[r["pool"]] = r
        except (ValueError, TypeError, KeyError, IndexError) as e:
            env.stderr.write("dashboard_lanes: parse codex_meter: %r\n" % e)

    if go_out is not None:
        try:
            for r in parse_go_usage(go_out):
                by_pool[r["pool"]] = r
        except (ValueError, TypeError, KeyError, IndexError) as e:
            env.stderr.write("dashboard_lanes: parse opencode_go: %r\n" % e)

    if cloudflare_out is not None:
        try:
            for r in parse_cloudflare_usage(cloudflare_out):
                by_pool[r["pool"]] = r
        except (ValueError, TypeError, KeyError, IndexError) as e:
            env.stderr.write(
                "dashboard_lanes: parse cloudflare_meter: %r\n" % e)

    if ollama_out is not None:
        try:
            for r in parse_ollama_usage(ollama_out):
                by_pool[r["pool"]] = r
        except (ValueError, TypeError, KeyError, IndexError) as e:
            env.stderr.write(
                "dashboard_lanes: parse ollama_meter: %r\n" % e)

    if console_out is not None:
        try:
            for r in parse_console_balance(console_out):
                by_pool[r["pool"]] = r
        except (ValueError, TypeError, KeyError, IndexError) as e:
            env.stderr.write(
                "dashboard_lanes: parse console_balance: %r\n" % e)

    # A row whose window has reset describes no current window: a kept row
    # is otherwise dated by this write and read as current (F966).
    now_dt = get_current_datetime(env)
    by_pool = {p: r for p, r in by_pool.items()
               if window_open(p, r, now_dt, env)}

    ordered_rows = []
    for p in POOL_ORDER:
        if p in by_pool:
            ordered_rows.append(by_pool[p])
    for p, r in by_pool.items():
        if p not in POOL_ORDER:
            ordered_rows.append(r)

    quota_text = json.dumps(ordered_rows, indent=2) + "\n"
    write_atomic(env.path("quota.json"), quota_text)

    claude_week = by_pool.get("Claude week")
    if claude_week is not None:
        actual = claude_week.get("used_pct")
        when = env.current_time()
        now_dt = get_current_datetime(env)
        local_tz = local_timezone(env)
        local_dt = now_dt.astimezone(local_tz)
        label = local_dt.strftime("%a %H:%M")
        idx = 0
        while idx < len(budget) and budget[idx].get("when", "") <= when:
            idx += 1
        # Only this run's reading: a kept row is not one, and dated now it
        # would undo a recorded reset (F1057).
        if claude_parsed:
            budget.insert(idx, {
                "when": when,
                "label": label,
                "target": None,
                "actual": actual,
            })
        write_atomic(
            env.path("budget.json"), json.dumps(budget, indent=2) + "\n"
        )

    # Whether this run read the Claude meter, for sweep_deferred (run after
    # the refresh has folded the reading into pools_history.json).
    write_atomic(env.path(CLAUDE_READING), json.dumps({
        "ok": claude_parsed and not refused, "at": env.current_time()}) + "\n")
    read_ci(env)
    return ""


CLAUDE_READING = "claude_reading.json"
# A good Claude reading says the reader works for this long; the refresh timer
# runs it every 15 minutes.
READER_FRESH_SECONDS = 2 * 3600


def claude_reader_works(env):
    """Whether the last `quota` run read and parsed the Claude meter, in the
    last READER_FRESH_SECONDS. No record, or an old one, is no answer."""
    try:
        with open(env.path(CLAUDE_READING), encoding="utf-8") as f:
            record = json.load(f)
        age = (get_current_datetime(env)
               - parse_iso_datetime(record["at"])).total_seconds()
        return record["ok"] is True and 0 <= age <= READER_FRESH_SECONDS
    except (OSError, ValueError, KeyError, TypeError):
        return False


# What systemd-run may take to queue the sweep's unit (--no-block returns
# once the start is queued, normally in milliseconds); a hung systemd-run is
# killed after this. sweep-deferred runs under the dashboard lock, so a hang
# costs the other hooks up to this long per sweep it starts (the launch
# sweep, then one per coordinator state).
SYSTEMD_RUN_SECONDS = 30


def outliving_command(env, command):
    """`command` as a unit of its own when this process runs in a systemd
    unit, else as is. The refresh unit is a oneshot with
    KillMode=control-group, and its end kills every process left in its
    cgroup (systemd.kill(5)): a child with start_new_session=True is still
    in the cgroup, so a sweep started from it was killed with the unit and
    woke nobody (F824, Main msg 252). systemd-run(1) starts the command as
    a transient service in the user manager (--user), outside that cgroup.
    Its own KillMode must be `process`: the sweep starts detached runs and
    drainers and exits, and control-group would kill them with it
    (systemd.kill(5), measured on this host: 0 of 15 survived; a --scope
    survived 5 of 15, since the unit can end before systemd-run has moved
    into the scope). --no-block returns once the start is queued,
    --collect frees the unit when it ends, --expand-environment=no keeps a
    `$` in a path as it is, and the transient unit's environment is the
    manager's, so what the sweep reads (PATH, HOME, DCFS_*) is passed with
    --setenv. INVOCATION_ID is set for every process a unit runs, not for
    the refresh unit alone: a sweep started by hand from another
    unit lands in a unit of its own as well, and keeps only PATH, HOME and
    DCFS_* of its shell's exports (not OPENCODE_*, TMPDIR).
    systemd-run is looked for on the environment's PATH."""
    environ = env.environ or {}
    run = shutil.which("systemd-run", path=environ.get("PATH"))
    if not environ.get("INVOCATION_ID") or not run:
        return list(command)
    names = [n for n in ("PATH", "HOME") if n in environ]
    names += sorted(n for n in environ if n.startswith("DCFS_"))
    return [run, "--user", "--collect", "--quiet", "--no-block",
            "--property=KillMode=process", "--expand-environment=no"] + [
        "--setenv=%s=%s" % (n, environ[n]) for n in names] + list(command)


def start_sweep(env, command):
    """Starts `command` so that it outlives the unit this runs in
    (outliving_command). A command wrapped in systemd-run is waited for:
    systemd-run returns once the start is queued, and a unit that ends
    before that kills the client and the sweep with it; its failure is
    said on env.stderr, not lost."""
    wrapped = outliving_command(env, command)
    launcher = getattr(env, "launcher", None) or subprocess.Popen
    child = launcher(
        wrapped, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
        stderr=(subprocess.PIPE if wrapped != list(command)
                else subprocess.DEVNULL),
        start_new_session=True, text=True,
        env=dict(env.environ) if env.environ else None)
    if wrapped == list(command):
        return
    try:
        _, err = child.communicate(timeout=SYSTEMD_RUN_SECONDS)
    except subprocess.TimeoutExpired:
        child.kill()
        child.communicate()
        env.stderr.write("dashboard_lanes: systemd-run did not return in "
                         "%d s\n" % SYSTEMD_RUN_SECONDS)
        return
    if child.returncode:
        env.stderr.write("dashboard_lanes: systemd-run exit %d: %s\n"
                         % (child.returncode, (err or "").strip()))


def sweep_deferred_launches(env):
    """Starts the sweep of the deferred launches when it has work.

    It has work when foreman.py has left a record in
    `state_dir`/deferred-launches, where it keeps them by default, or when
    admission's waiting set has work for its starter, the sweep
    (admission_waits). It does not wait for a Claude reading: a launch
    waits for its own pool, and the sweep is what asks again."""
    if not env.state_dir:
        return
    path = os.path.join(env.state_dir, "deferred-launches")
    if not (glob.glob(os.path.join(path, "dl-*.json"))
            or admission_waits(env)):
        return
    script = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                          "deferred_launch.py")
    try:
        start_sweep(env, [sys.executable, "-I", script, "--dir", path,
                          "sweep"])
    except (OSError, subprocess.SubprocessError) as e:
        env.stderr.write("dashboard_lanes: sweep of the deferred launches: "
                         "%r\n" % (e,))


def admission_waits(env):
    """Whether admission's ledger holds work for the starter.

    That is, whether the ledger in `env.state_dir` (admission.py's
    DEFAULT_RESERVATIONS) holds an entry of the waiting set, or a launch's
    reservation with no holder: a join's walk leaves one so, and its
    holder is null until the next decision's caller claims it
    (admission_reservations.Ledger.unclaimed_launches, what claim stamps).
    Either is the starter's to decide (F1100); a turn's is its drainer's.
    The ledger is read through admission's own reader, which takes no lock,
    and only read here. With none there is no work; one that cannot be read,
    or that the reader refuses, is said on `env.stderr` and starts
    nothing.
    """
    path = os.path.join(env.state_dir, admission_reservations.FILE_NAME)
    try:
        ledger = admission_reservations.read(path)
    except (OSError, ValueError) as e:
        env.stderr.write("dashboard_lanes: cannot read admission's ledger "
                         "%s: %s\n" % (path, e))
        return False
    return (bool(ledger.body.get("waiting"))
            or bool(ledger.unclaimed_launches()))


def sweep_main_inbox(env):
    """Starts `tell.py Main` without a message, the sweep of Main's inbox,
    when a message waits there (F972): it starts Main's drainer if none
    holds the lock, as a foreman's sweep does (Main 657: "do as foremen's
    inboxes already do"). It is the retry of a batch whose send failed: a
    drainer that fails leaves the batch and exits, and nothing else sends
    it until the next message to Main. It runs as a unit of its own, as the
    other sweeps do (start_sweep), so the drainer outlives the refresh."""
    if not env.state_dir or not main_inbox.waiting(env.state_dir):
        return
    script = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                          "tell.py")
    try:
        start_sweep(env, [sys.executable, "-I", script, "--state-dir",
                          env.state_dir, "Main"])
    except (OSError, subprocess.SubprocessError) as e:
        env.stderr.write("dashboard_lanes: sweep of Main's inbox: %r\n"
                         % (e,))


def deferral_rank(state):
    """(class, time, session file) of the coordinator whose session file is
    `state` and has a STATE.deferred: class 1 first, then the coordinator
    deferred first (`since`, kept over later refusals; the last refusal, `at`,
    for a file without one). A deferral that says no time goes last of its
    class (Main, 2026-11-09, msg 265)."""
    when = float("inf")
    try:
        with open(state + ".deferred", encoding="utf-8") as f:
            deferred = json.load(f)
        for key in ("since", "at"):
            value = deferred.get(key)
            if isinstance(value, (int, float)) and not isinstance(
                    value, bool):
                when = value
                break
    except (OSError, ValueError, AttributeError):
        pass
    return (priority_class.state_class(state), when, state)


def sweep_deferred(env):
    """Wakes the coordinators whose drainer deferred a batch (STATE.deferred,
    foreman_session.py) after a new Claude reading, or says that the reader
    failed. A coordinator waits for admission, and admission waits for a
    reading: a reading that does not come freezes every deferred coordinator,
    so it is written to deferred_stalled.json (F750: liveness_stall does not
    report it yet) and not skipped. A reading that came sweeps each coordinator
    once (a call of foreman_session.py with no message: its drainer asks
    admission again) and clears the notice. It runs after the refresh that
    folds the reading into the history admission reads. A deferred batch whose
    session state file is gone (a retired coordinator) is left alone. The
    coordinators go in order of class, then of the time of the first deferral
    (deferral_rank). It also starts the sweep of the deferred launches (F750,
    sweep_deferred_launches) and the sweep of Main's inbox (F972,
    sweep_main_inbox)."""
    sweep_deferred_launches(env)
    sweep_main_inbox(env)
    stalled = env.path("deferred_stalled.json")
    states = []
    if env.state_dir:
        for name in sorted(glob.glob(os.path.join(
                env.state_dir, "*.session.json.deferred"))):
            if os.path.exists(name[:-len(".deferred")]):
                states.append(name[:-len(".deferred")])
        states.sort(key=deferral_rank)
    claude_read = claude_reader_works(env)
    if not states or claude_read:
        try:
            os.unlink(stalled)
        except FileNotFoundError:
            pass
    if not states:
        return ""
    if claude_read:
        script = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                              "foreman_session.py")
        for state in states:
            try:
                start_sweep(env, [sys.executable, "-I", script, state])
            except (OSError, subprocess.SubprocessError) as e:
                env.stderr.write("dashboard_lanes: sweep %s: %r\n"
                                 % (state, e))
        return ""
    write_atomic(stalled, json.dumps({
        "reason": "reader failed", "at": env.current_time(),
        "deferred": states}, indent=2) + "\n")
    return ""


# The plan is prose: a status is whatever words a heading or table row uses,
# and no structured model of it exists, so the census reads those words. Each
# class is a regex over lower-case text; classify_state says how they combine.
STATE_WORDS = {
    "dropped": re.compile(r"\b(?:dropped|withdrawn|superseded)\b"),
    "parked": re.compile(r"\bparked\b"),
    "in_progress": re.compile(r"\b(?:in progress|started|dispatched)\b"),
    "done": re.compile(r"\b(?:done|merged)\b"),
    "queued": re.compile(r"\b(?:queued|backlog)\b"),
}
STEP_ID = r"\d+\.\d+[a-z]?"
# A `## N.M title` heading (also `## N.M-N.K`); `###` sub-sections are no step.
STEP_HEADING = re.compile(r"^## (%s(?:-%s)?)\s+(.*)$" % (STEP_ID, STEP_ID))
PHASE_ROW = re.compile(r"^\| (\d+) \| \[([^\]]*)\]\([^)]*\) \| (.*) \|$")
# A commit hash, or a range of two: 7 to 40 hex digits (checked below to have
# a digit and a letter, so that a number is not taken for one).
HASH_RANGE = re.compile(
    r"\b[0-9a-f]{7,40}\b(?:\.\.\b[0-9a-f]{7,40}\b)?")
# The log's merge line: a step, up to three plain words, "merged". A longer
# gap is a sentence about several steps ("25.47 slices a and b merged").
LOG_MERGED = re.compile(
    r"\b(%s)\b(?: [\w`'/-]+){0,3} merged\b(.*)" % STEP_ID)


def classify_state(text):
    """The census state named by the status words in text.

    Partly done is in progress: done and queued words together mean slices.
    """
    # "not started" says queued, and must not match "started".
    text = text.lower().replace("not started", "queued")
    found = {name for name, word in STATE_WORDS.items()
             if word.search(text)}
    for name in ("dropped", "parked"):
        if name in found:
            return name
    if "done" in found and found & {"queued", "in_progress"}:
        return "in_progress"
    for name in ("in_progress", "done", "queued"):
        if name in found:
            return name
    return "open"


def first_hash(text):
    for match in HASH_RANGE.finditer(text):
        digits = match.group(0).replace(".", "")
        if re.search(r"\d", digits) and re.search(r"[a-f]", digits):
            return match.group(0)
    return None


def log_merges(text):
    """{step: hash or None} of each step's last merge line in log.md."""
    merges = {}
    for line in text.splitlines():
        match = LOG_MERGED.search(line)
        if match:
            merges[match.group(1)] = first_hash(match.group(2))
    return merges


def plan_census(plan_dir):
    """The census rows of docs/plan: README phases, then phase file steps."""
    readme = read_text(os.path.join(plan_dir, "README.md"))
    merges = log_merges(read_text(os.path.join(plan_dir, "log.md")))
    phases = {}
    for number, line in enumerate(readme.splitlines(), 1):
        match = PHASE_ROW.match(line)
        if match:
            # Only the words before the first parenthesis are the phase's
            # own status; the rest recounts its steps.
            lead = match.group(3).partition(" (")[0]
            phases[int(match.group(1))] = [{
                "step": match.group(1),
                "phase": int(match.group(1)),
                "title": match.group(2),
                "state": classify_state(lead),
                "evidence": (first_hash(lead)
                             or "docs/plan/README.md:%d" % number),
            }]
    seen = set()
    phases_dir = os.path.join(plan_dir, "phases")
    for name in sorted(os.listdir(phases_dir)):
        if not name.endswith(".md"):
            continue
        text = read_text(os.path.join(phases_dir, name))
        for number, line in enumerate(text.splitlines(), 1):
            match = STEP_HEADING.match(line)
            if not match or match.group(1) in seen:
                continue
            step, rest = match.group(1), match.group(2)
            seen.add(step)
            title, _, status = rest.partition(" (")
            state = classify_state(status)
            if step in merges and state in ("open", "queued"):
                state = "done"
            phase = int(step.split(".")[0])
            phases.setdefault(phase, []).append({
                "step": step,
                "phase": phase,
                "title": title.strip(),
                "state": state,
                "evidence": (first_hash(status) or merges.get(step)
                             or "docs/plan/phases/%s:%d" % (name, number)),
            })
    return [row for phase in sorted(phases) for row in phases[phase]]


def regenerate_plan(env, force=False):
    """Writes plan.json from docs/plan if main moved since the last census.

    A checkout with no docs/plan/phases has no plan to count: nothing is
    written, so a plan.json made some other way stays.
    """
    if not os.path.isdir(os.path.join(env.main_repo, "docs", "plan",
                                      "phases")):
        return
    head = git_rev_parse(env, "HEAD")
    head_path = env.path("plan.head")
    recorded = read_text(head_path).strip() if os.path.exists(
        head_path) else None
    if not force and head is not None and head == recorded:
        return
    try:
        rows = plan_census(os.path.join(env.main_repo, "docs", "plan"))
    except OSError as e:
        # The rest of the Stop hook (the meter reads) does not wait on it.
        env.stderr.write("dashboard_lanes: plan census: %s\n" % e)
        return
    write_atomic(env.path("plan.json"), json.dumps(rows, indent=2) + "\n")
    if head is not None:
        write_atomic(head_path, head + "\n")


def plan(env):
    """Regenerates plan.json from docs/plan, whether or not main moved."""
    regenerate_plan(env, force=True)
    return ""


# The repository slug for gh CLI commands (from `git remote -v` of the main
# checkout, https://github.com/eatnumber1/dircachefs). Passed explicitly so
# that gh commands run from lane clones (which have local remote URLs) still
# resolve against GitHub.
CI_REPO = "eatnumber1/dircachefs"
CI_FIELDS = ("databaseId,headSha,conclusion,status,createdAt,workflowName,"
             "event")
UNFINISHED_RUNS = ("in_progress", "queued")


def read_ci(env):
    """Writes ci.json with the last 12 CI runs; keeps it if gh fails."""
    runner = getattr(env, "runner", None) or subprocess.run
    out = run_meter(
        ["gh", "run", "list", "--repo", CI_REPO, "--limit", "12",
         "--json", CI_FIELDS],
        runner,
        env,
        cwd=env.main_repo,
        # Bounds the child process, which cannot say it is stuck: a
        # bound on waiting, not a measurement; russ approved
        # 2026-11-05 (F485: one timeout per external call, no retry).
        timeout=60,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    if out is None:
        return ""
    runs = [
        {
            "run": str(r["databaseId"]),
            "workflow": r["workflowName"],
            "commit": r["headSha"][:8],
            "result": r["conclusion"] or r["status"],
            "trigger": r["event"],
            "started": r["createdAt"],
        }
        for r in json.loads(out)
    ]
    write_atomic(env.path("ci.json"), json.dumps(runs, indent=2) + "\n")
    return ""


def ci_read_due(env, origin):
    """Whether ci.json needs a read: origin/main moved since the last read
    (ci.read_sha), or a run is still unfinished. origin is None when the
    checkout has no origin/main, which is no reason on its own."""
    if origin is not None:
        recorded = None
        if os.path.exists(env.path("ci.read_sha")):
            recorded = read_text(env.path("ci.read_sha")).strip()
        if origin != recorded:
            return True
    runs = load_json(env.path("ci.json"), [])
    return any(r.get("result") in UNFINISHED_RUNS for r in runs)


def load_json(path, default):
    if not os.path.exists(path):
        return default
    return json.loads(read_text(path))


def frontmatter(env, subagent_type):
    """The key: value pairs of .claude/agents/<type>.md, or {}.

    Parsed by hand: the tool is standard library only, and the frontmatter
    is flat `key: value` lines.
    """
    path = os.path.join(env.agents_dir, subagent_type + ".md")
    if not os.path.exists(path):
        return {}
    lines = read_text(path).split("\n")
    pairs = {}
    for line in lines[1 : lines.index("---", 1)]:
        key, _, value = line.partition(":")
        pairs[key.strip()] = value.strip()
    return pairs


def clear_lane_override(env, lane):
    states_path = env.path("lane_states.json")
    states = load_json(states_path, {})
    if lane in states:
        del states[lane]
        write_atomic(states_path, json.dumps(states, indent=2) + "\n")


def record_agent(env, event):
    tool_input = event["tool_input"]
    response = event["tool_response"]
    if response["status"] != "async_launched":
        return
    front = frontmatter(env, tool_input["subagent_type"])
    match = LANE_IN_PROMPT.search(tool_input["prompt"])
    lane = "lane-" + match.group(1) if match else None
    if lane:
        clear_lane_override(env, lane)
    running = load_json(env.path("running.json"), {})
    running[response["agentId"]] = {
        "subagent_type": tool_input["subagent_type"],
        "description": tool_input["description"],
        "lane": lane,
        "model": tool_input.get("model")
        or response.get("resolvedModel")
        or front.get("model", ""),
        "effort": tool_input.get("effort") or front.get("effort", ""),
    }
    write_atomic(env.path("running.json"), json.dumps(running, indent=2))


def lane_branch(lane_dir):
    """The branch checked out in a lane (a linked worktree).

    A detached HEAD returns None.
    """
    dot_git = os.path.join(lane_dir, ".git")
    git_dir = dot_git
    if os.path.isfile(dot_git):
        gitdir = read_text(dot_git).partition(":")[2].strip()
        git_dir = os.path.join(lane_dir, gitdir)  # may be relative
    head = read_text(os.path.join(git_dir, "HEAD")).strip()
    if not head.startswith("ref: refs/heads/"):
        return None
    return head.removeprefix("ref: refs/heads/")


def step_of(branch):
    return branch.removeprefix("step-")


def agy_processes(env):
    """Maps a working directory to (model, label) of an agy running there."""
    found = {}
    for pid in os.listdir(env.proc_root):
        try:
            with open(os.path.join(env.proc_root, pid, "cmdline"), "rb") as f:
                text = f.read().decode(errors="replace")
        except OSError:  # the process exited, or is not one (/proc/self)
            continue
        argv = text.rstrip("\0").split("\0")
        if os.path.basename(argv[0]) != "agy":
            continue
        model = ""
        mode = ""
        sandboxed = False
        for i, arg in enumerate(argv):
            if arg == "--model" and i + 1 < len(argv):
                model = argv[i + 1]
            elif arg.startswith("--model="):
                model = arg.removeprefix("--model=")
            elif arg == "--mode" and i + 1 < len(argv):
                mode = argv[i + 1]
            elif arg.startswith("--mode="):
                mode = arg.removeprefix("--mode=")
            elif arg == "--sandbox":
                sandboxed = True
        label = "agy"
        if mode == "plan":
            label += ", read-only"
        if sandboxed:
            label += ", sandboxed"
        cwd = os.path.realpath(os.path.join(env.proc_root, pid, "cwd"))
        found[cwd] = (model, label)
    return found


def build_rows(env):
    config = load_json(env.path("config.json"), {})
    rows = [
        {
            "lane": "orchestrator",
            "step": "oversight, review, merges",
            "agent": "main session",
            "model": config.get("model", "Claude Opus 5.5"),
            "effort": config.get("effort", "default"),
            "state": "active",
        }
    ]
    running = load_json(env.path("running.json"), {})
    by_lane = {}
    for record in running.values():  # launch order
        by_lane.setdefault(record["lane"], []).append(record)
    agy = agy_processes(env)
    # A checkout with no lanes yet has no lanes directory.
    lane_names = (
        os.listdir(env.lanes_root) if os.path.isdir(env.lanes_root) else []
    )
    lanes = sorted(
        (int(m.group(1)), name)
        for name in lane_names
        if (m := LANE_DIR.match(name))
    )
    overrides = load_json(env.path("lane_states.json"), {})
    for _, name in lanes:
        lane_dir = os.path.join(env.lanes_root, name)
        row = {"lane": name, "step": "", "agent": "", "model": "",
               "effort": "", "state": "idle"}
        try:
            branch = lane_branch(lane_dir)
        except OSError:  # a lane that is not a worktree: show it empty
            rows.append(row)
            continue
        # The recorded agents on the lane, then an agy process there.
        records = by_lane.get(name, [])
        shown = [(r["subagent_type"], r["model"], r["effort"])
                 for r in records]
        if os.path.realpath(lane_dir) in agy:
            model, label = agy[os.path.realpath(lane_dir)]
            effort = EFFORT_SUFFIX.match(model)
            shown.append((label,
                          effort.group(1) if effort else model,
                          effort.group(2) if effort else ""))
        if shown:
            fallback = records[0]["description"] if records else ""
            row.update(
                step=step_of(branch) if branch else fallback,
                agent=", ".join(s[0] for s in shown),
                model=", ".join(s[1] for s in shown),
                effort=", ".join(s[2] for s in shown),
                state="running",
            )
        if name in overrides:
            ov = overrides[name]
            fallback = records[0]["description"] if records else ""
            step = step_of(branch) if branch else fallback
            row.update(
                step=step,
                agent=ov.get("note", ""),
                model="",
                effort="",
                state=ov.get("state", ""),
            )
        rows.append(row)
    return rows


def regenerate(env):
    """Writes lanes.json."""
    text = json.dumps(build_rows(env), indent=2) + "\n"
    write_atomic(env.path("lanes.json"), text)


def post_tool_use_context(env):
    """The PostToolUse output with the clerk ask, or ""."""
    regenerate(env)
    ask = clerk_ask(env, full_only=True)
    if not ask:
        return ""
    return json.dumps({"hookSpecificOutput": {
        "hookEventName": "PostToolUse",
        "additionalContext": ask,
    }})


def read_ledger(path):
    """Reads ledger rows as list of dicts. If file missing, returns []."""
    if not os.path.exists(path):
        return []
    text = read_text(path)
    lines = text.splitlines()
    if not lines:
        return []
    header = lines[0].split("\t")
    rows = []
    for line in lines[1:]:
        if not line.strip():
            continue
        vals = line.split("\t")
        if len(vals) < len(header):
            vals.extend([""] * (len(header) - len(vals)))
        rows.append(dict(zip(header, vals)))
    return rows


def write_ledger(path, rows):
    """Writes ledger rows atomically with LEDGER_HEADER."""
    lines = [LEDGER_HEADER]
    for r in rows:
        lines.append(
            "\t".join(str(r.get(col, "")) for col in LEDGER_COLUMNS) + "\n"
        )
    write_atomic(path, "".join(lines))


def extract_tokens_and_duration(data):
    """Extracts (tokens_str, duration_str) from event/response dict."""
    tokens = ""
    duration = ""
    if "tokens" in data and data["tokens"] is not None:
        tokens = str(data["tokens"])
    elif "total_tokens" in data and data["total_tokens"] is not None:
        tokens = str(data["total_tokens"])
    elif "usage" in data and isinstance(data["usage"], dict):
        u = data["usage"]
        if "total_tokens" in u and u["total_tokens"] is not None:
            tokens = str(u["total_tokens"])
        elif "tokens" in u and u["tokens"] is not None:
            tokens = str(u["tokens"])
        elif "input_tokens" in u and "output_tokens" in u:
            tokens = str(u["input_tokens"] + u["output_tokens"])

    if "duration_s" in data and data["duration_s"] is not None:
        duration = str(data["duration_s"])
    elif "duration" in data and data["duration"] is not None:
        duration = str(data["duration"])
    elif "duration_seconds" in data and data["duration_seconds"] is not None:
        duration = str(data["duration_seconds"])

    return tokens, duration


def resolve_step(env, prompt, description):
    """Resolves step from lane branch or falls back to description."""
    match = LANE_IN_PROMPT.search(prompt)
    if match:
        lane_dir = os.path.join(env.lanes_root, "lane-" + match.group(1))
        try:
            branch = lane_branch(lane_dir)
            if branch:
                return step_of(branch)
        except OSError:
            return description
    return description


def task_class_of(subagent_type, prompt):
    """The ledger's task class: the agent type's, except that a
    dcfs-mechanical dispatch of the clerk batch brief is of the clerk class."""
    if (subagent_type == "dcfs-mechanical"
            and prompt.startswith(CLERK_BRIEF_HEAD)):
        return "clerk"
    return TASK_CLASSES.get(subagent_type, "")


def mechanize_nudges(env):
    """The nudges for chores done by hand a second time today, each once.

    A chore class (CHORE_MECHANISMS) with two or more ledger rows
    dispatched today (UTC) and no file for its mechanism in the main checkout
    gets one line a day; mechanize.nudged remembers the day and class.
    """
    today = env.current_time()[:10]
    seen = collections.Counter(
        row["task_class"] for row in read_ledger(env.ledger_path())
        if row["dispatched"][:10] == today)
    path = env.path(NUDGED_FILE)
    nudged = read_text(path).splitlines() if os.path.exists(path) else []
    lines = []
    for task_class, mechanism in CHORE_MECHANISMS.items():
        key = "%s %s" % (today, task_class)
        if (seen[task_class] < 2 or key in nudged
                or os.path.exists(os.path.join(env.main_repo, mechanism))):
            continue
        nudged.append(key)
        lines.append("second manual %s today: mechanize it" % task_class)
    if lines:
        # Older days never match again: keep only today's.
        write_atomic(path, "".join(
            k + "\n" for k in nudged if k.startswith(today)))
    return lines


def record_ledger_dispatch(env, event):
    tool_input = event.get("tool_input", {})
    response = event.get("tool_response", {})
    agent_id = (response.get("agentId")
                or event.get("agent_id")
                or uuid.uuid4().hex[:8])
    subagent_type = tool_input.get("subagent_type", "")
    front = frontmatter(env, subagent_type)
    model = (tool_input.get("model")
             or response.get("resolvedModel")
             or front.get("model", ""))
    effort = tool_input.get("effort") or front.get("effort", "")
    step = resolve_step(env, tool_input.get("prompt", ""),
                        tool_input.get("description", ""))
    task_class = task_class_of(subagent_type, tool_input.get("prompt", ""))

    tokens, duration = "", ""
    if response.get("status") != "async_launched":
        tokens, duration = extract_tokens_and_duration(response)
        if not tokens and not duration:
            tokens, duration = extract_tokens_and_duration(event)

    row = {col: "" for col in LEDGER_COLUMNS}
    row.update({
        "id": agent_id,
        "dispatched": env.current_time(),
        "step": step,
        "task_class": task_class,
        "agent": subagent_type,
        "model": model,
        "effort": effort,
        "tokens": tokens,
        "duration_s": duration,
    })

    ledger_path = env.ledger_path()
    rows = read_ledger(ledger_path)
    rows.append(row)
    write_ledger(ledger_path, rows)


def transcript_entries(path):
    """The JSON objects of a transcript (JSONL), each with its line number.

    Raises ValueError saying why when the file cannot be trusted: it cannot
    be read, or a line is not a JSON object.
    """
    try:
        with open(os.path.expanduser(path), encoding="utf-8") as f:
            lines = f.read().splitlines()
    except OSError as e:
        raise ValueError("transcript %s unreadable: %s" % (path, e))
    entries = []
    for n, line in enumerate(lines, 1):
        if not line.strip():
            continue
        try:
            entry = json.loads(line)
        except ValueError:
            raise ValueError("transcript %s: line %d is not JSON" % (path, n))
        if not isinstance(entry, dict):
            raise ValueError("transcript %s: line %d is not an object"
                             % (path, n))
        entries.append((n, entry))
    return entries


def read_transcript_usage(path):
    """Sums the usage blocks of a subagent transcript (JSONL).

    Returns (usage, duration_s): usage maps each USAGE_KEYS ledger column to
    its total, duration_s is last minus first timestamp, in seconds (a
    string). Streaming writes one transcript line per content block of an
    assistant message, each repeating the message's usage block, so a message
    counts once, by its last usage block. Raises ValueError saying why when
    the totals cannot be trusted: no file, a malformed line, no usage block.
    """
    by_message = {}
    stamps = []
    for n, entry in transcript_entries(path):
        if isinstance(entry.get("timestamp"), str):
            stamps.append(entry["timestamp"])
        message = entry.get("message")
        if not isinstance(message, dict):
            continue
        usage = message.get("usage")
        if not isinstance(usage, dict):
            continue
        by_message[message.get("id") or "line%d" % n] = usage
    if not by_message:
        raise ValueError("transcript %s: no usage blocks" % path)
    totals = {col: 0 for col, _ in USAGE_KEYS}
    for usage in by_message.values():
        for col, key in USAGE_KEYS:
            value = usage.get(key, 0)
            if isinstance(value, int):
                totals[col] += value
    duration = ""
    if len(stamps) >= 2:
        first, last = parse_iso_datetime(stamps[0]), parse_iso_datetime(
            stamps[-1])
        duration = str(round((last - first).total_seconds()))
    return totals, duration


ORCHESTRATOR = "orchestrator"
ORCHESTRATOR_READER = "orchestrator-session"
SESSION_STATE = "orchestrator_sessions.json"


def utc_time(stamp):
    """A transcript timestamp as an aware UTC time; no offset means UTC."""
    when = parse_iso_datetime(stamp)
    if when.tzinfo is None:
        when = when.replace(tzinfo=datetime.timezone.utc)
    return when.astimezone(datetime.timezone.utc)


def usage_counts(usage):
    return {col: usage[key] if isinstance(usage.get(key), int) else 0
            for col, key in USAGE_KEYS}


def add_message(days, tail, mid, found):
    """Counts one message on its day; a message `tail` already has (written
    across two reads) replaces its earlier count. Returns its tail entry."""
    prior = tail.get(mid)
    day = days.setdefault(
        prior["day"] if prior else found["first"].strftime("%Y-%m-%d"),
        {"usage": {col: 0 for col, _ in USAGE_KEYS},
         "first": found["first"].isoformat(),
         "last": found["last"].isoformat(), "model": "", "model_at": ""})
    counts = usage_counts(found["usage"])
    for col, value in counts.items():
        day["usage"][col] += value - (prior["usage"][col] if prior else 0)
    day["first"] = min(day["first"], found["first"].isoformat())
    day["last"] = max(day["last"], found["last"].isoformat())
    model = found["model"]
    if (isinstance(model, str) and not model.startswith("<")
            and found["first"].isoformat() >= day["model_at"]):
        day.update(model=model, model_at=found["first"].isoformat())
    return {"day": prior["day"] if prior else found["first"].strftime(
        "%Y-%m-%d"), "usage": counts}


def fold_transcript(path, state):
    """Counts what was appended to a main session's transcript since `state`
    last looked, into its per-day sums; returns (the lines skipped, whether
    any message was counted).

    `state` is {"offset", "days", "tail"}: the byte after the last whole
    line read, each UTC day's usage, first and last time and model, and the
    messages of the last read. A message counts once, by its last usage block
    and on the day of its first timestamp; one with no timestamp has no day
    and is left out. A transcript shorter than `offset` was replaced and is
    read from its start. An unfinished last line waits for the next read.
    Raises ValueError saying why when the transcript cannot be trusted.
    """
    path = os.path.expanduser(path)
    messages = {}
    skipped = 0
    try:
        if os.path.getsize(path) < state["offset"]:
            state.update(offset=0, days={}, tail={})
        with open(path, "rb") as f:
            f.seek(state["offset"])
            for raw in f:
                if not raw.endswith(b"\n"):
                    break
                state["offset"] += len(raw)
                try:
                    entry = json.loads(raw)
                except ValueError:
                    entry = None
                if not isinstance(entry, dict):
                    skipped += 1
                    continue
                message = entry.get("message")
                if not isinstance(message, dict) or not isinstance(
                        message.get("usage"), dict):
                    continue
                if not isinstance(entry.get("timestamp"), str):
                    continue
                when = utc_time(entry["timestamp"])
                found = messages.setdefault(
                    message.get("id") or "at%d" % state["offset"],
                    {"first": when, "last": when})
                found.update(last=when, usage=message["usage"],
                             model=message.get("model"))
    except OSError as e:
        raise ValueError("transcript %s unreadable: %s" % (path, e))
    # Lines without usage leave the last messages as they were: the next read
    # may still carry the rest of one of them.
    if messages:
        state["tail"] = {
            mid: add_message(state["days"], state["tail"], mid, found)
            for mid, found in messages.items()}
    return skipped, bool(messages)


def orchestrator_rows(session, days):
    """{ledger id: row} for each UTC day of a main session."""
    rows = {}
    for day, found in days.items():
        first = datetime.datetime.fromisoformat(found["first"])
        last = datetime.datetime.fromisoformat(found["last"])
        row = {col: "" for col in LEDGER_COLUMNS}
        for col, value in found["usage"].items():
            row[col] = str(value)
        row.update({
            "id": "orch-%s-%s" % (session[:8], day.replace("-", "")),
            "dispatched": first.strftime("%Y-%m-%dT%H:%M:%SZ"),
            "step": ORCHESTRATOR, "task_class": ORCHESTRATOR,
            "agent": ORCHESTRATOR, "model": found["model"],
            "tokens": str(sum(found["usage"].values())),
            "duration_s": str(round((last - first).total_seconds())),
            "notes": "orchestrator session=%s; day=%s" % (session, day)})
        rows[row["id"]] = row
    return rows


def upsert_ledger_rows(env, found):
    """Adds or updates ledger rows by id; only the columns a row of `found`
    fills are set, so a verdict written by hand on it stays."""
    rows = read_ledger(env.ledger_path())
    by_id = {r.get("id"): r for r in rows}
    changed = False
    for row_id, row in found.items():
        mine = {col: value for col, value in row.items() if value != ""}
        if row_id not in by_id:
            rows.append(row)
            changed = True
        elif any(by_id[row_id].get(col, "") != value
                 for col, value in mine.items()):
            by_id[row_id].update(mine)
            changed = True
    if changed:
        write_ledger(env.ledger_path(), rows)


def launch_orchestrator_reader(env, event):
    """Has the main session's transcript read, detached.

    The ledger had no row for the orchestrator's own Claude session, so the
    meter's weekly percent was shared among the logged work alone. A real
    transcript is over 100 MB and takes 19 s to read, which is longer than
    this hook may run, so the hook only checks the event and launches the
    reader. A session that runs in a lane is foreman's, which logs its own
    row.
    """
    session, path = event.get("session_id"), event.get("transcript_path")
    if not isinstance(session, str) or not isinstance(path, str) or not (
            session and path):
        return
    cwd = event.get("cwd")
    if isinstance(cwd, str) and (cwd.startswith(env.lanes_root + os.sep)
                                 or LANE_IN_PROMPT.search(cwd)):
        return
    launch_reader(env, ORCHESTRATOR_READER, [session, path])


def orchestrator_session(env, args):
    """`orchestrator-session SESSION TRANSCRIPT`: logs the session's tokens.

    Reads what was appended to the transcript since the last read (the
    position is kept in SESSION_STATE) and keeps a ledger row per UTC day, so
    a day's tokens fall in the week they were spent in. It runs outside the
    dashboard lock, which only the ledger write takes, so the other hooks do
    not wait on a long first read; a lock of its own keeps two readers from
    reading the same bytes.
    """
    if len(args) != 2:
        raise ValueError("usage: orchestrator-session SESSION TRANSCRIPT")
    session, path = args
    os.makedirs(env.dashboard_dir, exist_ok=True)
    with open(env.path("orchestrator_sessions.lock"), "w") as guard:
        fcntl.flock(guard, fcntl.LOCK_EX)
        states = load_json(env.path(SESSION_STATE), {})
        state = states.get(session) or {"offset": 0, "days": {}, "tail": {}}
        before = state["offset"]
        skipped, counted = fold_transcript(path, state)
        if skipped:
            env.stderr.write(
                "dashboard_lanes: orchestrator session: skipped %d lines "
                "that are not JSON objects\n" % skipped)
        if state["offset"] == before:
            return ""
        if counted:
            with lock(env):
                upsert_ledger_rows(
                    env, orchestrator_rows(session, state["days"]))
        states[session] = state
        write_atomic(env.path(SESSION_STATE), json.dumps(states) + "\n")
    return ""


def fill_from_transcript(row, path):
    """Puts a transcript's token totals and duration into a ledger row."""
    totals, duration = read_transcript_usage(path)
    for col, value in totals.items():
        row[col] = str(value)
    row["tokens"] = str(sum(totals.values()))
    if duration:
        row["duration_s"] = duration


def record_ledger_stop(env, event):
    agent_id = event.get("agent_id")
    if not agent_id:
        return
    tokens, duration = extract_tokens_and_duration(event)
    transcript = event.get("agent_transcript_path")
    ledger_path = env.ledger_path()
    rows = read_ledger(ledger_path)
    for r in reversed(rows):
        if r.get("id") == agent_id:
            break
    else:
        return
    if transcript:
        try:
            fill_from_transcript(r, transcript)
        except ValueError as e:
            env.stderr.write("dashboard_lanes: ledger: %s\n" % e)
    if tokens:
        r["tokens"] = tokens
    if duration:
        r["duration_s"] = duration
    write_ledger(ledger_path, rows)


def find_transcript(env, agent_id):
    """Finds agent_id's transcript under the projects directory, or None."""
    pattern = os.path.join(env.projects_dir, "*", "*", "subagents",
                           "agent-%s.jsonl" % glob.escape(agent_id))
    found = sorted(glob.glob(pattern))
    return found[-1] if found else None


def ledger_backfill_tokens(env, args):
    """Fills rows with empty tokens from their agents' transcripts."""
    if args:
        raise ValueError("usage: ledger backfill-tokens")
    ledger_path = env.ledger_path()
    rows = read_ledger(ledger_path)
    filled = missing = failed = 0
    for r in rows:
        if r.get("tokens"):
            continue
        path = find_transcript(env, r.get("id", "")) if r.get("id") else None
        if path is None:
            missing += 1
            continue
        try:
            fill_from_transcript(r, path)
            filled += 1
        except ValueError as e:
            env.stderr.write("dashboard_lanes: ledger: %s\n" % e)
            failed += 1
    write_ledger(ledger_path, rows)
    return "filled %d, no transcript %d, failed %d\n" % (
        filled, missing, failed)


def transcript_start(path):
    """Returns (first timestamp, first model) of a readable transcript."""
    stamp, model = "", ""
    with open(os.path.expanduser(path), encoding="utf-8") as f:
        for line in f:
            entry = json.loads(line) if line.strip() else {}
            if not stamp and isinstance(entry.get("timestamp"), str):
                stamp = entry["timestamp"]
            message = entry.get("message")
            if isinstance(message, dict) and isinstance(
                    message.get("model"), str) and not model:
                if not message["model"].startswith("<"):
                    model = message["model"]
            if stamp and model:
                break
    return stamp, model


def restore_row(path, meta_path):
    """Builds a ledger row from a subagent's transcript and meta.json.

    Raises ValueError (saying why) when either file cannot be trusted.
    """
    agent_id = os.path.basename(meta_path)[len("agent-"):-len(".meta.json")]
    try:
        with open(meta_path, encoding="utf-8") as f:
            meta = json.load(f)
    except (OSError, ValueError) as e:
        raise ValueError("meta %s unreadable: %s" % (meta_path, e))
    if not isinstance(meta, dict):
        raise ValueError("meta %s is not an object" % meta_path)
    row = {col: "" for col in LEDGER_COLUMNS}
    fill_from_transcript(row, path)
    stamp, model = transcript_start(path)
    if not stamp:
        raise ValueError("transcript %s: no timestamp" % path)
    agent = str(meta.get("agentType", ""))
    row.update({
        "id": agent_id,
        "dispatched": parse_iso_datetime(stamp).astimezone(
            datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "step": str(meta.get("description", "")),
        "task_class": TASK_CLASSES.get(agent, ""),
        "agent": agent,
        "model": model,
    })
    return row


def ledger_restore_missing(env, args):
    """Re-adds rows for subagents that have transcripts but no ledger row."""
    since = ""
    if args and args[0] == "--since" and len(args) == 2:
        since = parse_iso_datetime(args[1]).astimezone(
            datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    elif args:
        raise ValueError("usage: ledger restore-missing [--since ISO]")
    ledger_path = env.ledger_path()
    rows = read_ledger(ledger_path)
    have = {r.get("id") for r in rows}
    pattern = os.path.join(env.projects_dir, "*", "*", "subagents",
                           "agent-*.meta.json")
    added = []
    for meta_path in sorted(glob.glob(pattern)):
        name = os.path.basename(meta_path)
        agent_id = name[len("agent-"):-len(".meta.json")]
        transcript = meta_path[:-len(".meta.json")] + ".jsonl"
        if agent_id in have:
            continue
        try:
            row = restore_row(transcript, meta_path)
        except (OSError, ValueError) as e:
            env.stderr.write("dashboard_lanes: ledger: %s\n" % e)
            continue
        if row["dispatched"] >= since:
            added.append(row)
            have.add(agent_id)
    if added:
        for row in sorted(added, key=lambda r: r["dispatched"]):
            at = len(rows)
            while at > 0 and rows[at - 1].get(
                    "dispatched", "") > row["dispatched"]:
                at -= 1
            rows.insert(at, row)
        write_ledger(ledger_path, rows)
    return "restored %d\n" % len(added)


def parse_key_value_args(args):
    """Parses list of arguments as dict of key-value pairs."""
    kwargs = {}
    i = 0
    while i < len(args):
        arg = args[i]
        if arg.startswith("--"):
            key = arg[2:]
            if "=" in key:
                k, v = key.split("=", 1)
                kwargs[k.replace("-", "_")] = v
            elif i + 1 < len(args) and not args[i + 1].startswith("-"):
                kwargs[key.replace("-", "_")] = args[i + 1]
                i += 1
            else:
                kwargs[key.replace("-", "_")] = ""
        elif "=" in arg:
            k, v = arg.split("=", 1)
            kwargs[k.replace("-", "_")] = v
        else:
            if "id" not in kwargs:
                kwargs["id"] = arg
        i += 1
    return kwargs


def ledger_add(env, args):
    kwargs = parse_key_value_args(args)
    job_id = kwargs.get("id") or uuid.uuid4().hex[:8]
    agent = kwargs.get("agent", "agy")
    model = kwargs.get("model", "")
    effort = kwargs.get("effort", "")
    m = EFFORT_SUFFIX.match(model)
    if m:
        model = m.group(1)
        if not effort:
            effort = m.group(2)
    task_class = kwargs.get("task_class") or TASK_CLASSES.get(agent, "")

    row = {col: "" for col in LEDGER_COLUMNS}
    row.update({
        "id": job_id,
        "dispatched": kwargs.get("dispatched") or env.current_time(),
        "step": kwargs.get("step", ""),
        "task_class": task_class,
        "agent": agent,
        "model": model,
        "effort": effort,
        "tokens": kwargs.get("tokens", ""),
        "duration_s": kwargs.get("duration_s", ""),
        "rounds": kwargs.get("rounds", ""),
        "blockers": kwargs.get("blockers", ""),
        "shoulds": kwargs.get("shoulds", ""),
        "nits": kwargs.get("nits", ""),
        "escapes": kwargs.get("escapes", ""),
        "verdict": kwargs.get("verdict", ""),
        "notes": kwargs.get("notes", ""),
    })
    for col, _ in USAGE_KEYS:
        row[col] = kwargs.get(col, "")

    ledger_path = env.ledger_path()
    rows = read_ledger(ledger_path)
    rows.append(row)
    write_ledger(ledger_path, rows)
    return ""


def ledger_set(env, args):
    if len(args) < 2:
        raise ValueError("usage: ledger set ID field=value ...")
    job_id = args[0]
    updates = {}
    for arg in args[1:]:
        if "=" in arg:
            k, v = arg.split("=", 1)
            updates[k.strip().replace("-", "_")] = v.strip()
        else:
            raise ValueError("invalid field=value argument: %r" % arg)

    ledger_path = env.ledger_path()
    rows = read_ledger(ledger_path)
    updated = False
    for r in rows:
        if r.get("id") == job_id:
            for k, v in updates.items():
                if k in LEDGER_COLUMNS:
                    r[k] = v
            updated = True
            break
    if not updated:
        raise KeyError("ledger: no row with id %r" % job_id)
    write_ledger(ledger_path, rows)
    return ""


# foreman writes "parent=STEP" as one "; "-separated token of a row's notes.
PARENT_TOKEN = re.compile(r"(?:^|; )parent=([^;]+)")


def ledger_parent(row):
    """Returns the step whose subagent delegated this row's job, or ""."""
    m = PARENT_TOKEN.search(row.get("notes", ""))
    return m.group(1).strip() if m else ""


def ledger_by_parent(env, args):
    """Per step: its own rows' tokens and its delegated rows' tokens.

    A row naming a parent in its notes is delegated work and counts for
    that parent; any other row counts for its own step. With STEP, only
    that step is listed. Tokens are summed as the ledger holds them (cache
    reads included). delegated_pct is a token share, not a cost share: own
    rows are mostly Claude's and delegated rows Gemini's, which are priced
    differently; this report does not split by the agent column.
    """
    if len(args) > 1:
        raise ValueError("usage: ledger by-parent [STEP]")
    totals = {}
    for r in read_ledger(env.ledger_path()):
        parent = ledger_parent(r)
        step = parent or r.get("step", "")
        t = totals.setdefault(step, [0, 0, 0])
        tokens = int(r.get("tokens") or 0)
        if parent:
            t[1] += tokens
            t[2] += 1
        else:
            t[0] += tokens
    if args:
        totals = {args[0]: totals.get(args[0], [0, 0, 0])}
    lines = ["step\town_tokens\tdelegated_tokens\tdelegated_rows"
             "\tdelegated_pct\n"]
    for step in sorted(totals):
        own, delegated, count = totals[step]
        pct = 100.0 * delegated / (own + delegated) if own + delegated else 0.0
        lines.append("%s\t%d\t%d\t%d\t%.1f\n"
                     % (step, own, delegated, count, pct))
    return "".join(lines)


def ledger(env, args):
    if not args:
        raise ValueError(
            "ledger requires a subcommand (add, set, backfill-tokens, "
            "restore-missing or by-parent)")
    sub = args[0]
    if sub == "add":
        return ledger_add(env, args[1:])
    elif sub == "set":
        return ledger_set(env, args[1:])
    elif sub == "backfill-tokens":
        return ledger_backfill_tokens(env, args[1:])
    elif sub == "restore-missing":
        return ledger_restore_missing(env, args[1:])
    elif sub == "by-parent":
        return ledger_by_parent(env, args[1:])
    else:
        raise ValueError("unknown ledger subcommand: %r" % sub)


def lane_state(env, args):
    if len(args) < 2:
        raise ValueError(
            "usage: lane-state LANE STATE [NOTE] or lane-state LANE clear"
        )
    lane = args[0]
    if not lane.startswith("lane-") and lane.isdigit():
        lane = "lane-" + lane
    states_path = env.path("lane_states.json")
    states = load_json(states_path, {})
    action = args[1]
    if action == "clear":
        states.pop(lane, None)
    else:
        note = " ".join(args[2:]) if len(args) > 2 else ""
        states[lane] = {"state": action, "note": note}
    write_atomic(states_path, json.dumps(states, indent=2) + "\n")
    regenerate(env)
    return ""


def clerk_items(env):
    """The queued clerk items, in order: one per line of clerk_queue.md."""
    path = env.path("clerk_queue.md")
    if not os.path.exists(path):
        return []
    # Not splitlines(): it also breaks at \r, \x0b and \u2028.
    return [line for line in read_text(path).split("\n") if line]


def clerk_add(env, words):
    # One item per line: a newline in the text would split it in two (read
    # back in text mode, a \r is a newline too).
    text = " ".join(words).replace("\n", " ").replace("\r", " ").strip()
    # A flag is a mistaken invocation (--help), not an item.
    if not text or any(w.startswith("-") for w in words):
        raise ValueError("usage: clerk-queue add TEXT...")
    items = clerk_items(env)
    items.append(text)
    write_atomic(env.path("clerk_queue.md"),
                 "".join(item + "\n" for item in items))
    return ""


# "docs/plan/followups/F12.tsv: add row F12: ..." (and, in items queued before
# F853, "docs/plan/followups.tsv: add row F12: ...").
ADD_ROW = re.compile(r"followups(?:\.tsv|/F\d+\.tsv): add row (F\d+):")


def row_ids_on_main(env):
    """The followups row ids main has (followups.ids_at: the files of
    docs/plan/followups/, one per row, F853). A git failure raises."""
    ids, _ = followups.ids_at(
        lambda *args: run_git(env.main_repo, *args), "main")
    return {row_id for row_id in ids if followups.ID_RE.match(row_id)}


def rows_on_main(env, items):
    """The ids of the add-row items that main has a followups row for
    already. A git failure is no answer, so the item is kept (a duplicate row
    is caught later by land)."""
    wanted = {m.group(1) for m in map(ADD_ROW.search, items) if m}
    if not wanted:
        return set()
    try:
        return row_ids_on_main(env) & wanted
    except (subprocess.CalledProcessError, OSError):
        return set()


def clerk_drain(env):
    """The clerk brief for the queue, which it empties; "" if it is empty.

    The brief is pasted into one dcfs-mechanical dispatch. The marker holds
    stop() back from asking for another clerk until that clerk stops.
    """
    items = clerk_items(env)
    if not items:
        return ""
    satisfied = rows_on_main(env, items)
    if satisfied:
        # An add-row item for an id main has: the branch carried the row
        # itself (F524).
        items = [item for item in items
                 if ADD_ROW.search(item) is None or
                 ADD_ROW.search(item).group(1) not in satisfied]
        if not items:
            os.remove(env.path("clerk_queue.md"))
            return ""
    lines = [CLERK_BRIEF_HEAD]
    lines += ["%d. %s" % (n, item) for n, item in enumerate(items, 1)]
    lines.append(CLERK_CLOSING)
    brief = "\n".join(lines) + "\n"
    # Written before the queue goes: output the caller loses (F235) is
    # otherwise 16 queued items gone.
    write_atomic(env.path("clerk_brief.last.md"), brief)
    os.remove(env.path("clerk_queue.md"))
    write_atomic(env.path(CLERK_MARKER), "")
    return brief


def clerk_queue(env, args):
    if not args:
        raise ValueError("clerk-queue requires a subcommand (add or drain)")
    if args[0] == "add":
        return clerk_add(env, args[1:])
    if args[0] == "drain":
        return clerk_drain(env)
    raise ValueError("unknown clerk-queue subcommand: %r" % args[0])


def f_numbers_in(text):
    """Every F<n> token in text, as ints."""
    return [int(n) for n in re.findall(r"\bF(\d+)\b", text)]


F_ISSUED = "f_numbers.issued"
# The lock of f_numbers.issued alone (F998), not the dashboard lock: an
# allocation reads the queue and main but writes only that file.
F_LOCK = "f_numbers.lock"
# Issued by hand before f_numbers.issued existed, and its followups row is
# only queued. Only check counts it: its step branch and queued item already
# keep allocate past it, and a seed in allocate would start every test
# fixture at F261.
F_SEEDED = (260,)
# The step label of a commit subject: F258 in "process: F258: ...".
SUBJECT_F_NUMBER = re.compile(r"^(?:[^:\s]+: )*F(\d+)")


def run_git(cwd, *args):
    """The stdout of a git command; a failure raises."""
    return subprocess.run(
        ["git"] + list(args), cwd=cwd, stdout=subprocess.PIPE,
        stderr=subprocess.DEVNULL, text=True, check=True).stdout


def issued_f_numbers(env):
    """The numbers f-number allocate handed out."""
    used = []
    path = env.path(F_ISSUED)
    if os.path.exists(path):
        used += f_numbers_in(read_text(path))
    return used


def merged_f_numbers(env):
    """The numbers main shows as used: a followups row id or the step label
    of a commit subject. Read with git, so no checkout of main is needed. A
    git failure raises; a main without docs/plan/followups/ has no rows.
    """
    used = [int(row_id[1:]) for row_id in row_ids_on_main(env)]
    for subject in run_git(
            env.main_repo, "log", "--format=%s", "main").split("\n"):
        match = SUBJECT_F_NUMBER.match(subject)
        if match:
            used.append(int(match.group(1)))
    return used


def branch_f_numbers(env):
    """The numbers of the step-F<n>* branches of the main repository and of
    every lane clone. A lane directory with no .git is skipped (a clone not
    yet made); any other git failure raises, so no number is handed out.
    """
    used = []
    repos = [env.main_repo] + sorted(
        path for path in glob.glob(os.path.join(env.lanes_root, "lane-*"))
        if os.path.lexists(os.path.join(path, ".git")))
    for repo in repos:
        names = run_git(repo, "for-each-ref", "--format=%(refname:short)",
                        "refs/heads/step-F*")
        for name in names.split("\n"):
            match = re.match(r"step-F(\d+)", name)
            if match:
                used.append(int(match.group(1)))
    return used


def f_number_max(env):
    """The highest F number in use, 0 if none.

    In use means: issued by this tool (f_numbers.issued, which outlives
    drains and clerk runs), used by merged work on main, a token of a queued
    clerk item or of the last drained brief (their rows are not written yet)
    or a step-F<n>* branch of this or another lane (an in-flight step has no
    row). A git failure raises, so no number is handed out.
    """
    used = [0] + issued_f_numbers(env) + merged_f_numbers(env)
    for item in clerk_items(env):
        used += f_numbers_in(item)
    brief = env.path("clerk_brief.last.md")
    if os.path.exists(brief):
        used += f_numbers_in(read_text(brief))
    return max(used + branch_f_numbers(env))


def f_number_check(env, args):
    """Says issued or unissued for an F<n>: the allocator handed it out, or
    main shows it as used. A step branch alone does not count: foreman asks
    this before a dispatch, and a branch can be made by hand.
    """
    if len(args) != 1 or not re.fullmatch(r"F\d+", args[0]):
        raise ValueError("usage: f-number check F<n>")
    n = int(args[0][1:])
    taken = (n in F_SEEDED or n in issued_f_numbers(env)
             or n in merged_f_numbers(env))
    return "issued\n" if taken else "unissued\n"


def f_number_rows(env, args, stdout):
    """Checks a lane's new followups rows against the register.

    As land does (land.py:followups_ids_problem), but in the
    lane before review (F1413). The register is this host's, outside any
    Bazel sandbox, hence a command here and not a test. Exit 0 when every
    new row is issued, 1 when one is not, 2 when there is no answer: a
    new row meets a missing or unreadable register, git fails, or HEAD has
    no rows. Bad usage also exits 2 (dashboard_lanes_test.py:FNumberRowsTest).
    """
    if len(args) != 1:
        stdout.write("usage: f-number rows LANE\n")
        return 2
    lane = args[0]
    try:
        git = functools.partial(run_git, lane)
        new, _ = followups.ids_at(git, "HEAD")
        old, _ = followups.ids_at(git, "origin/main")
    except (OSError, subprocess.SubprocessError) as error:
        stdout.write("no answer: git failed in %s: %s\n" % (lane, error))
        return 2
    if not new:
        stdout.write("no answer: HEAD has no followups rows\n")
        return 2
    added = [row for row in new if row not in old]
    if not added:
        stdout.write("no new followups row\n")
        return 0
    register = env.path(F_ISSUED)
    if not os.path.exists(register):
        stdout.write("no answer: the register %s is missing\n" % register)
        return 2
    try:
        issued = {"F%d" % n for n in issued_f_numbers(env)}
    except (OSError, ValueError) as error:
        stdout.write("no answer: the register %s cannot be read: %s\n"
                     % (register, error))
        return 2
    issued |= {"F%d" % n for n in F_SEEDED}
    unissued = followups.unissued_ids(added, issued)
    for row_id in unissued:
        path = (row_id if row_id.startswith(followups.FOLLOWUPS_DIR_PATH + "/")
                else followups.row_file(row_id))
        stdout.write(
            "unissued: %s: take a number from "
            "`python3 -I tools/agents/dashboard_lanes.py f-number allocate "
            "TEXT` and renumber the row\n" % path)
    if unissued:
        return 1
    stdout.write("issued: %s\n" % ", ".join(added))
    return 0


def f_number(env, args):
    """Allocates the next free F number; the row is the branch's.

    Runs under its own lock (F_LOCK), so two callers never get one number
    and none waits for a refresh's dashboard lock (F998). The
    number is recorded in f_numbers.issued, where it stays taken for good
    and where land reads it: land refuses a new followups row whose number
    is not there (F524). Rows on main only add to the taken set. Prints the
    number.
    """
    if args and args[0] == "check":
        return f_number_check(env, args[1:])
    if not args or args[0] != "allocate":
        raise ValueError("usage: f-number allocate TEXT...")
    words = args[1:]
    text = " ".join(words).replace("\n", " ").replace("\r", " ").strip()
    if not text or any(w.startswith("-") for w in words):
        raise ValueError("usage: f-number allocate TEXT...")
    number = "F%d" % (f_number_max(env) + 1)
    with open(env.path(F_ISSUED), "a", encoding="utf-8") as f:
        f.write(number + "\n")
    # The row lands with the author's branch, and land refuses a new row
    # whose number is not issued here (F524); a clerk item too would add it
    # a second time.
    return number + "\n"


def clear_clerk_marker(env):
    path = env.path(CLERK_MARKER)
    if os.path.exists(path):
        os.remove(path)


def clerk_ask(env, full_only=False):
    """The sentence asking for a clerk, or "" when none is due.

    A batch of CLERK_BATCH items asks even with agents running. Fewer wait
    for a stop with no agent running, so that nothing is left unasked;
    full_only leaves those to the Stop hook.
    """
    items = clerk_items(env)
    if not items or os.path.exists(env.path(CLERK_MARKER)):
        return ""
    running = load_json(env.path("running.json"), {})
    if (running or full_only) and len(items) < CLERK_BATCH:
        return ""
    return ("Clerk queue has %d items: run `dashboard_lanes.py clerk-queue "
            "drain` and dispatch one dcfs-mechanical clerk (effort low) with "
            "its output." % len(items))


def post_agent(env, event):
    # An agent_id means a subagent made this call: its launches are not
    # lanes of the orchestrator.
    if "agent_id" in event:
        return ""
    record_agent(env, event)
    try:
        record_ledger_dispatch(env, event)
    except (OSError, ValueError, KeyError) as e:
        env.stderr.write("dashboard_lanes: ledger: %r\n" % e)
    return post_tool_use_context(env)


def post_message(env, event):
    # SendMessage resumes a finished agent: SubagentStop dropped its
    # record, so bring it back from the finished map.
    if "agent_id" in event:
        return ""
    target = event["tool_input"].get("to")
    finished = load_json(env.path("finished.json"), {})
    if target not in finished:
        return ""
    running = load_json(env.path("running.json"), {})
    record = finished.pop(target)
    lane = record.get("lane")
    if lane:
        clear_lane_override(env, lane)
    running[target] = record
    write_atomic(env.path("running.json"), json.dumps(running, indent=2))
    write_atomic(env.path("finished.json"), json.dumps(finished, indent=2))
    return post_tool_use_context(env)


def subagent_stop(env, event):
    running = load_json(env.path("running.json"), {})
    # Agents we never recorded stop too: foreground agents, subagents'
    # own launches, and agents launched before the hooks were installed.
    record = running.pop(event["agent_id"], None)
    write_atomic(env.path("running.json"), json.dumps(running, indent=2))
    if record is not None:
        finished = load_json(env.path("finished.json"), {})
        finished.pop(event["agent_id"], None)
        # Re-insert so a resumed agent counts as most recent.
        finished[event["agent_id"]] = record
        kept = dict(list(finished.items())[-FINISHED_KEPT:])
        write_atomic(env.path("finished.json"), json.dumps(kept, indent=2))
        if record["subagent_type"] == "dcfs-mechanical":
            clear_clerk_marker(env)
    regenerate(env)
    try:
        record_ledger_stop(env, event)
    except (OSError, ValueError, KeyError) as e:
        env.stderr.write("dashboard_lanes: ledger: %r\n" % e)
    return ""


def launch_reader(env, command, args=()):
    cmd = [sys.executable, "-I", os.path.abspath(__file__), command, *args]
    launcher = getattr(env, "launcher", None) or subprocess.Popen
    log_path = env.path("%s.log" % command)
    child_env = dict(env.environ) if env.environ else dict(os.environ)
    child_env["DCFS_DASHBOARD_DIR"] = env.dashboard_dir
    try:
        with open(os.devnull, "r") as devnull, open(
            log_path, "a", encoding="utf-8"
        ) as log_file:
            launcher(
                cmd,
                stdin=devnull,
                stdout=log_file,
                stderr=log_file,
                start_new_session=True,
                env=child_env,
            )
    except (OSError, subprocess.SubprocessError) as e:
        env.stderr.write("dashboard_lanes: launch %s: %r\n" % (command, e))


def stop(env, event):
    # A subagent's stop is not the session's, and stop_hook_active means the
    # session is already continuing (another hook blocked it): stay quiet,
    # so that no message is added to it.
    if "agent_id" in event or event.get("stop_hook_active"):
        return ""

    launch_orchestrator_reader(env, event)

    regenerate(env)
    regenerate_sloc(env)
    regenerate_plan(env)

    # The Stop hook reads the meters at most hourly, beside the dashboard
    # refresh timer's reading every 15 minutes. The meter reading is an
    # approved timer exception (docs/rules/process/agent-timers.md), since
    # the meters cannot signal: "I approve this exception *because* I'm
    # sometimes spending credits out-of-band" (russ, 2026-10-17).
    read_at_path = env.path("quota.read_at")
    should_read = True
    if os.path.exists(read_at_path):
        try:
            read_at_dt = parse_iso_datetime(read_text(read_at_path).strip())
            now_dt = get_current_datetime(env)
            if (now_dt - read_at_dt).total_seconds() < 3600:
                should_read = False
        except (ValueError, OSError) as e:
            env.stderr.write("dashboard_lanes: parse read_at: %r\n" % e)

    if should_read:
        write_atomic(read_at_path, env.current_time() + "\n")
        launch_reader(env, "quota")

    # A CI read is launched by events: origin/main moved, or a run is
    # unfinished (then once per Stop, as the session stops).
    origin = git_rev_parse(env, "origin/main")
    if ci_read_due(env, origin):
        write_atomic(env.path("ci.read_sha"), (origin or "") + "\n")
        launch_reader(env, "ci")

    # Nothing here blocks, since a block forces an extra turn (30 or more on
    # 2026-10-18); the clerk ask and the nudges are a systemMessage, which
    # the user sees.
    nags = [clerk_ask(env)] + mechanize_nudges(env)
    text = " ".join(nag for nag in nags if nag)
    return json.dumps({"systemMessage": text}) if text else ""


def show(env):
    return read_text(env.path("lanes.json"))


def lock(env, name="lock"):
    """Holds the dashboard lock (or the lock file `name` beside it) until the
    returned file is closed.

    Hooks run concurrently (a subagent stopping while another launches); a
    blocking flock makes each command's read-modify-write whole, and it
    waits for the other hook's exit, not for a time.
    """
    os.makedirs(env.dashboard_dir, exist_ok=True)
    f = open(env.path(name), "w")
    fcntl.flock(f, fcntl.LOCK_EX)
    return f


def effort_time(text):
    """Parse record times as UTC when the writer omitted an offset."""
    when = datetime.datetime.fromisoformat(text.replace("Z", "+00:00"))
    return when if when.tzinfo else when.replace(tzinfo=datetime.timezone.utc)


def effort_count(count, noun):
    """Count a noun, singular for one: "1 invalid line", "2 invalid lines"."""
    return "%d %s%s" % (count, noun, "" if count == 1 else "s")


def effort_jsonl(path, since, until):
    """Return window records and an explicit count of invalid lines.

    admission.record_decision and foreman_session.record_spend append one
    JSON object per line; an interrupted append must not hide earlier rows.
    """
    rows, skipped = [], 0
    with open(path, encoding="utf-8") as stream:
        for line in stream:
            if not line.strip():
                continue
            try:
                row = json.loads(line)
                if not isinstance(row, dict):
                    raise ValueError("not an object")
                when = effort_time(row["at"])
            except (ValueError, KeyError, TypeError, AttributeError):
                skipped += 1
                continue
            if since <= when <= until:
                rows.append(row)
    return rows, skipped


def effort_decisions(path, since, until):
    """Return the admission-decisions section lines and the pools named.

    The pools are the meter section's known pools: a decision may name a
    pool the history file has not recorded yet.
    """
    lines = [
        "2. Admission decisions",
        "Measured recorded decisions, not starts and not cost; admission "
        "charges nothing.",
        "A write that fails is dropped silently: counts are a lower bound.",
        "A waiting entry appears once per judgment: refusals per owner are "
        "judgments, not jobs.",
        "The file starts 2026-11-29 04:19 PST (2026-11-29T12:19:00Z).",
    ]
    try:
        rows, skipped = effort_jsonl(path, since, until)
    except (OSError, UnicodeError) as error:
        lines.append("unmeasurable: decisions unavailable: %s" % error)
        return lines, set()
    groups, names, invalid = effort_decision_groups(rows)
    skipped += invalid
    for (pool, owner, kind), (counts, reasons) in sorted(groups.items()):
        common = "none"
        if reasons:
            most = max(reasons.values())
            common = "; ".join("%s (%d)" % (reason, count)
                               for reason, count in sorted(reasons.items())
                               if count == most)
        lines.append("%s | %s | %s: measured admitted=%d refused=%d; "
                     "commonest refusals: %s" % (
                         pool, owner, kind, counts["admitted"],
                         counts["refused"], common))
    if not groups:
        lines.append("No recorded decisions in the window; "
                     "not proof of no work.")
    lines.append("%s skipped (including a torn last line)."
                 % effort_count(skipped, "invalid line"))
    return lines, names


def effort_decision_groups(rows):
    """Group valid decision rows by (pool, owner, kind), counting invalids."""
    groups = {}
    names = set()
    invalid = 0
    for row in rows:
        pools = row.get("pools")
        if (type(row.get("admitted")) is not bool
                or row.get("kind") not in ("job", "turn", "review")
                or not isinstance(row.get("owner"), str)
                or not isinstance(pools, list)
                or any(not isinstance(pool, dict)
                       or not isinstance(pool.get("name"), str)
                       for pool in pools)):
            invalid += 1
            continue
        pool_names = {pool["name"] for pool in pools}
        names.update(pool_names)
        for pool in sorted(pool_names) or ["(no pool)"]:
            key = (pool, row["owner"], row["kind"])
            counts, reasons = groups.setdefault(
                key, (collections.Counter(), collections.Counter()))
            counts["admitted" if row["admitted"] else "refused"] += 1
            if not row["admitted"]:
                reasons[str(row.get("reason") or "(no reason recorded)")] += 1
    return groups, names, invalid


def effort_meter(path, since, until, known_pools):
    """Return the meter-rise section lines for one pools-history file.

    A pool with an invalid row whose time is unknown or inside the window,
    or with fewer than two in-window readings, is named as unmeasurable, so
    a broken record does not vanish into a count: a dropped in-window
    reading could only lower the pool's rise. A row outside the window takes
    no part in the rise, so an invalid one is only counted as skipped.
    """
    lines = [
        "1. Meter rise",
        "Measured points: sum of positive differences between consecutive "
        "in-window readings per pool; a drop is a reset and adds nothing.",
        "Only the meter measures quota; no baseline before the first reading "
        "or extrapolation to the window edges. Pools are not added together.",
    ]
    try:
        with open(path, encoding="utf-8") as stream:
            rows = json.load(stream)
        if not isinstance(rows, list):
            raise ValueError("history is not a list")
    except (OSError, ValueError, UnicodeError) as error:
        return lines + ["unmeasurable: history unavailable: %s" % error]
    readings, broken, skipped = effort_meter_readings(
        rows, since, until, known_pools)
    for name in broken:
        readings.setdefault(name, [])
    for name, values in sorted(readings.items()):
        values.sort(key=lambda value: value[0])
        if name in broken:
            lines.append("%s: unmeasurable: invalid history records" % name)
            continue
        if len(values) < 2:
            why = "no readings" if not values else "only one reading"
            lines.append("%s: unmeasurable: %s in the window" % (name, why))
            continue
        rise = sum(max(0, right[1] - left[1])
                   for left, right in zip(values, values[1:]))
        lines.append("%s: measured %s points (%d readings, %s .. %s)" % (
            name, round(rise, 6), len(values), values[0][0].isoformat(),
            values[-1][0].isoformat()))
    if not readings:
        lines.append("unmeasurable: no readings or known pools")
    if skipped:
        lines.append("%s skipped." % effort_count(skipped,
                                                  "invalid history row"))
    return lines


def effort_meter_readings(rows, since, until, known_pools):
    """Collect in-window readings per pool; name pools with invalid rows.

    A row's pool name and time are read before the rest of the row is
    validated, so a torn or bad row still names the pool it broke; a bad
    row whose time is outside the window breaks no pool.
    """
    readings = {name: [] for name in known_pools}
    broken = set()
    skipped = 0
    for row in rows:
        name = None
        if isinstance(row, dict):
            pool = row.get("pool")
            if isinstance(pool, str):
                name = pool
        when = None
        try:
            if name is None:
                raise ValueError("pool is not a name")
            when = effort_time(row["when"])
            used = float(row["used_pct"])
            if not math.isfinite(used) or not 0 <= used <= 100:
                raise ValueError("invalid percentage")
        except (KeyError, ValueError, TypeError, AttributeError):
            skipped += 1
            if name is not None:
                readings.setdefault(name, [])
                if when is None or since <= when <= until:
                    broken.add(name)
            continue
        readings.setdefault(name, [])
        if since <= when <= until:
            readings[name].append((when, used))
    return readings, broken, skipped


def effort_spend(directory, efforts, since, until):
    """Return the coordinators' draw section lines from the spend files.

    Each foreman's turns are summed at list price; a file whose rows are
    all invalid is unmeasurable, never a measured zero.
    """
    lines = [
        "3. Coordinators' draw",
        "Measured dollars at CLI list price (costUSD summed over each "
        "turn's models), not meter points; no fixed-rate conversion.",
        "Spend files exist since 303f58f61 (2026-11-29), only for drainer "
        "turns; missing earlier turns cannot be reconstructed as zero.",
    ]
    try:
        with open(efforts, encoding="utf-8") as stream:
            roster = tell.foremen(stream.read())
    except (OSError, UnicodeError) as error:
        roster = {}
        lines.append("unmeasurable: coordinator roster unavailable: %s" % error)
    paths = {os.path.join(directory, "foreman-%d.session.json.spend.jsonl" % n)
             for n in roster.values()}
    paths.update(glob.glob(os.path.join(
        directory, "foreman-*.session.json.spend.jsonl")))
    for path in sorted(paths):
        lines.append(effort_spend_line(path, roster, since, until))
    if not paths:
        lines.append("unmeasurable: no coordinator spend files "
                     "or roster entries")
    lines += [
        "Main, Brooks and the Concierge: unattributed; no spend files. The "
        "old transcript reader counted cache reads, not list-price dollars.",
        "Unattributed meter rise: not numerically separable from these "
        "dollars; "
        "includes worker use, missing coordinator turns and possibly russ's "
        "own Max use, which the meter cannot distinguish from ours.",
        "No estimated figures: the records do not justify an attribution rate.",
    ]
    return lines


def effort_spend_line(path, roster, since, until):
    """Sum one foreman's in-window spend rows into one report line."""
    number = tell.foreman_number(path)
    name = next((name for name, n in roster.items()
                 if str(n) == number), "unknown")
    label = "%s (foreman-%s)" % (name, number)
    try:
        rows, skipped = effort_jsonl(path, since, until)
    except FileNotFoundError:
        return label + ": unmeasurable: no spend file"
    except (OSError, UnicodeError) as error:
        return label + ": unmeasurable: spend unavailable: %s" % error
    amounts = []
    for row in rows:
        try:
            usd = float(row["usd"])
            if not math.isfinite(usd) or usd < 0:
                raise ValueError("invalid dollars")
        except (KeyError, ValueError, TypeError):
            skipped += 1
            continue
        amounts.append(usd)
    if not amounts:
        why = ("no valid recorded turns; %s skipped"
               % effort_count(skipped, "invalid line")
               if skipped else "no recorded turns in the window")
        return label + ": unmeasurable: " + why
    return "%s: measured $%s list price (%s; %s skipped)" % (
        label, round(math.fsum(amounts), 6),
        effort_count(len(amounts), "recorded turn"),
        effort_count(skipped, "invalid line"))


def effort_path(path, environ):
    """Expand a leading ~ against the injected environment's HOME.

    As os.path.expanduser, but reading `environ` (Env.environ), not the
    process's; a ~user path is left as it is. With no HOME, ~ is "/", as in
    Env.from_environ, where os.path.expanduser would read the passwd home.
    """
    home = environ.get("HOME", "/")
    if path == "~":
        return home
    if path.startswith("~/"):
        return os.path.join(home, path[2:])
    return path


def effort_report(argv, stdout, stderr, env):
    """Read independent records without taking the dashboard write lock.

    `env` gives HOME for the ~ of the paths (Env.environ) and the time an
    omitted --until stands for (Env.current_time).
    """
    parser = argparse.ArgumentParser(prog="dashboard_lanes effort-report")
    parser.add_argument("--since", required=True)
    parser.add_argument("--until")
    parser.add_argument("--pools-history", default=(
        "~/.cache/dcfs-dashboard/pools_history.json"))
    parser.add_argument("--decisions-log", default=(
        "~/.cache/dcfs/admission_decisions.jsonl"))
    parser.add_argument("--sessions", default="~/.cache/dcfs")
    parser.add_argument("--efforts", default=tell.DEFAULT_EFFORTS)
    # argparse's help and usage are operator output, not hook diagnostics.
    with contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(stderr):
        try:
            args = parser.parse_args(argv)
        except SystemExit as error:
            return error.code
    try:
        since = effort_time(args.since)
        until = effort_time(args.until or env.current_time())
        if until < since:
            raise ValueError("--until precedes --since")
    except ValueError as error:
        stderr.write("effort report: %s\n" % error)
        return 1
    decisions, pools = effort_decisions(
        effort_path(args.decisions_log, env.environ), since, until)
    lines = ["effort report %s .. %s" % (since.isoformat(), until.isoformat()),
             ""]
    lines += effort_meter(effort_path(args.pools_history, env.environ),
                          since, until, pools)
    lines += [""] + decisions + [""]
    lines += effort_spend(effort_path(args.sessions, env.environ),
                          effort_path(args.efforts, env.environ), since, until)
    stdout.write("\n".join(lines) + "\n")
    return 0


# Hook commands take the hook's JSON event.
HOOKS = {"post-agent": post_agent, "post-message": post_message,
         "subagent-stop": subagent_stop, "stop": stop}
# The others are run by hand and read no stdin.
MANUAL = {"show": show, "quota": quota, "ci": read_ci, "plan": plan,
          "sweep-deferred": sweep_deferred}


# A table dispatch, not argparse: a hook must exit 0 with one line on
# stderr whatever it is given, and argparse exits 2 on a bad command line.
def main(argv, stdin=sys.stdin, stdout=sys.stdout, stderr=sys.stderr,
         env=None, console_opener=urllib.request.urlopen):
    """Runs one subcommand; returns 0, but for three operators' own codes.

    `console-balance`, `effort-report` and `f-number rows` return their own
    exit codes; every other subcommand returns 0.

    `console_opener` is the HTTP opener `console-balance` reads the Console
    with (console_balance.fetch).

    A hook that exits nonzero or crashes can wedge the Claude Code session
    (a Stop hook that errors keeps the session from finishing), and the
    dashboard is a convenience, so any failure (malformed input, a state
    file of the wrong type or unreadable) is reported in one line on stderr
    and the hook succeeds silently.
    """
    if argv[:1] == ["console-balance"]:
        # An operator command, not a hook, so outside the blanket except
        # below: the audit's own exit code (3 poisoned, 2 expired, 1 a
        # failed read) is the answer and a crash must not read as clean. The
        # freeze lets console_balance have no binary of its own (F1218).
        return console_balance.main(
            argv[1:], opener=console_opener, stdout=stdout, stderr=stderr)
    env = env or Env.from_environ(os.environ)
    env.stderr = stderr
    if argv[:1] == ["effort-report"]:
        return effort_report(argv[1:], stdout, stderr, env)
    if argv[:2] == ["f-number", "rows"]:
        # A check, not a hook: its exit code is the answer, so it is outside
        # the blanket except below, and it only reads, so it takes no lock.
        return f_number_rows(env, argv[2:], stdout)
    try:
        if argv[0] == ORCHESTRATOR_READER:
            # Not under the dashboard lock: it takes it for the ledger write.
            stdout.write(orchestrator_session(env, argv[1:]))
        else:
            if argv[0] == "f-number":
                # F998: numbers have their own lock, so an allocation (an
                # outage's row among them) never waits for a refresh.
                with lock(env, F_LOCK):
                    stdout.write(f_number(env, argv[1:]))
                return 0
            with lock(env):
                if argv[0] == "ledger":
                    stdout.write(ledger(env, argv[1:]))
                elif argv[0] == "meter-reset":
                    stdout.write(meter_reset(env, argv[1:]))
                elif argv[0] == "lane-state":
                    stdout.write(lane_state(env, argv[1:]))
                elif argv[0] == "clerk-queue":
                    stdout.write(clerk_queue(env, argv[1:]))
                elif argv[0] in MANUAL:
                    stdout.write(MANUAL[argv[0]](env))
                else:
                    event = json.loads(stdin.read() or "{}")
                    if not isinstance(event, dict):
                        raise ValueError("hook input is not a JSON object")
                    stdout.write(HOOKS[argv[0]](env, event))
    except (
        OSError,
        ValueError,
        KeyError,
        IndexError,
        TypeError,
        AttributeError,
        subprocess.SubprocessError,
    ) as e:
        stderr.write("dashboard_lanes: %s: %r\n" % (argv[0] if argv else "", e))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
