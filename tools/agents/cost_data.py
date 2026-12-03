# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""What each role and model costs and delivers, and how the pools stand.

The functions take plain values (ledger rows, foreman's runs, meter readings,
the pool rows of the dashboard, the plan README's text) and so serve both the
dashboard's refresh and the cost_model.py command: dashboard.py draws what
they make, and the two callers find the inputs. Only `load_runs` and
`load_chains` read files: the foreman runs' tokens.json and the model-chain
files. See README.md in this directory ("cost_model").

`build` makes, per role (worker, fix, review, survey, clerk) and per answering
model, over a window: the jobs, their tokens, the percent of each pool's week
(through quota_share.py, the dashboard's one conversion), the dollars of paid
API rows, and the outcomes (workers: merged or not and fix rounds; reviewers:
findings by severity and how many were later fixed). A figure nobody measured
is None in the JSON and the word "unmeasured" in the text, never 0. `plan`
puts each weekly pool's reserve and spend forecast beside its price to its
reset.

A job is one foreman session (tokens.json under the foreman runs) or, where
a ledger row has no such run, one ledger row. The readings are
dashboard.week_readings's; the merged steps are the ledger's merged verdicts
and the commits on main.
"""

import dataclasses
import datetime
import os
import re
import sys

# python3 -I does not put the script's directory on sys.path.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cost_reserve  # noqa: E402
import dashboard_base as base  # noqa: E402
import dashboard_lanes as lanes  # noqa: E402
import model_chain  # noqa: E402
import pick_cost  # noqa: E402
import pool_price  # noqa: E402
import quota_share  # noqa: E402

ROLES = ("worker", "fix", "review", "survey", "clerk")
# Rows the five roles do not name, listed after them.
OTHER_ROLES = ("orchestrator", "trial", "unclassified")
# The ledger's task_class (README.md, "dispatch ledger") by the role it does.
TASK_ROLES = {
    "mechanical": "worker", "implementation": "worker",
    "investigation": "worker", "protocol": "worker", "fix": "fix",
    "review": "review", "style-review": "review", "clerk": "clerk",
    "trial": "trial",
    # dashboard_lanes.py's Stop hook logs the orchestrator's own sessions.
    "orchestrator": "orchestrator",
}
# Explore is the read-only search agent (its description in the agent list).
SURVEY_AGENT = "Explore"
# What foreman's modes do: a single run is a worker without review rounds, a
# read-only run is a survey (foreman.py: "A survey runs in plan mode").
MODE_ROLES = {"orchestrator": "worker", "single": "worker",
              "read-only": "survey"}
# foreman's sessions: add_session says "role is worker, fix, review or single".
SESSION_ROLES = {"worker": "worker", "fix": "fix", "review": "review"}
FOREMAN_NOTE = re.compile(r"^foreman mode=([\w-]+)")
# foreman.record_ledger_row's breakdown names each session and its tokens:
# worker=10100; review1=5000; fix1=2000.
WORKER_NOTE = re.compile(r"; worker=")
REVIEW_NOTE = re.compile(r"; review\d+=")
# foreman.py --deciding-review records this in the run's note: a read-only
# run that decides a merge is a review, where any other read-only run is a
# survey.
DECIDING_NOTE = re.compile(r"(?:^|; )deciding-review\b")
# foreman.CLAUDE_LEDGER_AGENT: the agent column of a Claude session's row.
CLAUDE_AGENT = "claude-cli"
# agy names the effort in the model it reports (gemini-3.8-flash-high,
# claude-opus-5-5-high).
EFFORT_SUFFIX = re.compile(r"-(?:low|medium|high)$")
ALIASES = ("haiku", "sonnet", "opus")
KNOWN_MODEL = re.compile(r"claude-[\w.+-]+|gemini-[\w.+-]+|haiku|sonnet|opus")
UNPOOLED = "unpooled"
# The dollars a ledger note records, "cost $2.24" (the dispatch ledger's
# notes of OpenCode rows) or foreman's "cost_usd=0.4114".
NOTE_USD = re.compile(r"cost \$(\d+(?:\.\d+)?)")
NOTE_LIST_USD = re.compile(r"cost_usd=(\d+(?:\.\d+)?)")
TOKEN_KEYS = ("total", "input", "output", "cache_read", "cache_creation")
# A finding is recorded as blocker and a remark as remark (F903); should,
# nit and preference are grades of rows recorded before F875.
SEVERITIES = ("blocker", "remark", "should", "nit", "preference")
FINDINGS_SOURCE = "docs/plan/review-findings/"
SOURCES = base.SHARE_SOURCES + [
    FINDINGS_SOURCE, "~/.cache/dcfs/foreman-runs/*/tokens.json"]
DATA_NOTES = [
    "tokens count the cache reads and creations, as the ledger does",
    "a paid API row's dollars are the cost its notes record; a row whose "
    "notes record none is unmeasured, not free",
    "list_usd is the list price the claude CLI reports for a session of the "
    "plan, not money paid",
    "a finding is the reviewer's by the model its reviewer column names, "
    "which may be an alias or a model that did not answer the review",
    "fix_rounds are the ledger's rounds column of the worker's row",
    "the week is shared among every ledger row of the pool, whatever the "
    "window asked for",
]
# A chain is for an agent's role (model_chain.ROLES); the cost of a merged
# step is measured per job role (TASK_ROLES), so this is the job role whose
# cost stands for each chain role. The four worker roles share `worker`: the
# ledger's task_class is not kept on a job.
CHAIN_WORK = {
    "dcfs-mechanical": "worker", "dcfs-implementer": "worker",
    "dcfs-investigator": "worker", "dcfs-protocol": "worker",
    "dcfs-reviewer": "review", "dcfs-style-reviewer": "review",
    "dcfs-rules-reviewer": "review",
    "clerk": "clerk", "survey": "survey"}
# The agent column foreman writes for each backend, which tells the pool an
# entry draws (foreman.LEDGER_AGENTS).
# foreman's api backend is the claude CLI on the API credit: its entry
# api/MODEL names a provider, so pool_label gives it no weekly pool, and its
# ledger row, which notes requested=api/MODEL, draws none either
# (quota_share.pool_of).
BACKEND_AGENTS = {"agy": "agy", "claude": CLAUDE_AGENT, "opencode": "opencode",
                  "api": CLAUDE_AGENT}
# Providers that draw no weekly pool and are not billed per token.
UNMETERED_KINDS = ("free", "local")
# The unit of a cost per merged step: points of a weekly pool, or dollars.
COST_PP = "pp"
COST_USD = "usd"
# A chosen display bound with no outside source: the price is sampled at
# twelve equal steps from now to the reset, which draws as a smooth curve in a
# few hundred pixels and lands on the reset itself.
CURVE_SAMPLES = 12
PLAN_SOURCES = base.SHARE_SOURCES + [
    "docs/plan/README.md", "tools/agents/config/model_chains.toml",
    "~/.config/dcfs/model_chains.toml",
    "~/.cache/dcfs/model_availability.json"]
PLAN_NOTES = [
    "the pick is the choice by loss that model_chain.py pick makes "
    "(pick_cost.py), among the models no mark or paused pool blocks: the "
    "loss is price x cost per merged step, or 0 on a free pool or a "
    "surplus; entries rank by an unknown loss after a known one, then the "
    "lowest loss plus a penalty per tier, the window that ends first, the "
    "shortest service, the better tier, local then free capacity and the "
    "name; a role whose chain declares no tiers goes by chain order; pick "
    "also ranks an entry admission refuses now last and gates a Go model by "
    "the console's windows, which the plan does not (it asks no admission "
    "view)",
    "forecast = points used now + the queue's demand before the reset; the "
    "price curve holds the points left at the reading, so it is the price if "
    "nothing more is spent before the reset",
    "reserve = min(queue steps, merge rate x days to reset) x points per "
    "deciding review on the pool, kept for deciding reviews until the reset; "
    "free = remaining - reserve (cost_reserve.py). A job that is not a "
    "deciding review may not dip into the reserve; a deciding review is "
    "refused only by an empty pool. The five-hour window is checked by "
    "foreman at the moment of use and is not in the gate shown here",
    "the spend forecast carries the spend rate of the last six hours to "
    "the reset, and ends where it falls to the reserve",
]
# The free, rate-limited pools whose idle hours are lost for good (russ and
# the orchestrator, 2026-10-24: "nvidia, cloudflare, yubaba"); the
# cloudflare pool is Workers AI (model_chains.toml, [providers]). Counted by
# the provider of a ledger row's model.
FREE_RATE_LIMITED = ("nvidia", "cloudflare-workers-ai", "yubaba")
# The last day, in hourly bins.
BUSY_HOURS = 24
HOUR = datetime.timedelta(hours=1)


@dataclasses.dataclass
class Job:
    when: str
    step: str
    role: str
    model: str
    agent: str
    pool: str
    tokens: dict
    usd: float = None
    list_usd: float = None
    rounds: int = None
    pct: float = None


def canonical(spec):
    """The model's name: claude-haiku-5-5 from anthropic/claude-haiku-5-5#low,
    gemini-3.8-flash from agy's gemini-3.8-flash-high."""
    name = EFFORT_SUFFIX.sub("", base.model_name(spec).strip())
    return name or base.NO_MODEL


def finding_model(reviewer):
    """The model a findings row's reviewer column names, as `canonical`.

    The column is many spellings (dcfs-style-reviewer/claude-haiku-5-5/high,
    Argon/gemini-4-argon/high, Sonnet (fresh)); a column that names no model
    stands for itself.
    """
    for part in reviewer.split("/"):
        name = canonical(part)
        for candidate in (name, name.split()[0]):
            if KNOWN_MODEL.fullmatch(candidate):
                return candidate
    return reviewer.strip().lower() or base.NO_MODEL


def pool_label(agent, model, when=""):
    """The weekly pool a job dispatched `when` draws, "paid:PROVIDER" for a
    paid API model, or UNPOOLED (free, local or unknown).

    A job with no dispatch day draws the pool of a row with no date, as
    quota_share.pool_of gives it."""
    pool = quota_share.pool_of({"agent": agent, "model": model,
                                "dispatched": when})
    if pool is not None:
        return pool
    provider = model_chain.provider_of(model.strip().lower())
    if "/" in model and provider in (quota_share.PAID_PROVIDERS
                                     + quota_share.CREDIT_PROVIDERS):
        return quota_share.paid_label(provider)
    return UNPOOLED


def is_paid(label):
    return label.startswith(quota_share.PAID_PREFIX)


def row_role(row):
    """The role a ledger row of a subagent or a hand-run job did."""
    if row["agent"] == SURVEY_AGENT:
        return "survey"
    role = TASK_ROLES.get(row.get("task_class", ""))
    if role:
        return role
    if "review" in row["agent"]:
        return "review"
    return "worker" if row["agent"].startswith("dcfs-") else "unclassified"


def float_in(pattern, text):
    found = pattern.search(text)
    return float(found.group(1)) if found else None


def tokens_of_row(row):
    return {key: base.as_int(row.get(column, ""))
            for key, column in (
                ("total", "tokens"), ("input", "input_tokens"),
                ("output", "output_tokens"),
                ("cache_read", "cache_read_tokens"),
                ("cache_creation", "cache_creation_tokens"))}


def tokens_of_session(session):
    """A session's tokens as the ledger counts them, or None for a count
    foreman could not report (a claude session the CLI never reported on)."""
    usage = session["usage"]
    parts = {"input": usage.get("input_tokens"),
             "output": usage.get("output_tokens"),
             "cache_read": usage.get("cache_read_tokens"),
             "cache_creation": session.get("cache_creation_tokens")}
    # An agy session reports no cache creation (foreman.record_ledger_row): it
    # adds nothing to the total, and the figure stays None.
    wanted = [usage.get("total_tokens"), parts["cache_read"],
              parts["cache_creation"] or 0]
    parts["total"] = None if None in wanted else sum(wanted)
    return parts


def row_job(row, role, model=None):
    """One job for a whole ledger row."""
    model = model or row["model"]
    label = pool_label(row["agent"], model, row["dispatched"])
    notes = row.get("notes", "")
    return Job(
        when=row["dispatched"], step=base.ledger_step(row), role=role,
        model=canonical(model), agent=row["agent"], pool=label,
        tokens=tokens_of_row(row),
        usd=float_in(NOTE_USD, notes) if is_paid(label) else None,
        list_usd=float_in(NOTE_LIST_USD, notes),
        rounds=base.as_int(row.get("rounds", "")))


def foreman_role(mode, notes):
    """The role of a foreman row whose sessions name none, by the mode and
    the notes.

    A read-only run that says deciding-review is a review. An orchestrator
    run writes a row for its claude sessions and one for its agy sessions
    (foreman.finish); a row that names reviews and no worker is the
    reviewers' alone.
    """
    if DECIDING_NOTE.search(notes):
        return "review"
    if (mode == "orchestrator" and REVIEW_NOTE.search(notes)
            and not WORKER_NOTE.search(notes)):
        return "review"
    return MODE_ROLES.get(mode, "unclassified")


def session_jobs(row, mode, run, notes):
    """The jobs of a foreman row's sessions, or None if the run does not
    account for the row.

    The row holds the sessions of one backend (foreman.finish writes a row
    for the claude sessions and one for the agy sessions, told apart by
    cost_usd). It is accounted for when the sessions' tokens add up to the
    row's, so a rerun that replaced the run's files is not mixed in.
    """
    claude = row["agent"] == CLAUDE_AGENT
    sessions = [s for s in run.get("sessions", [])
                if ("cost_usd" in s) == claude]
    tokens = [tokens_of_session(s) for s in sessions]
    want = base.as_int(row["tokens"])
    if (not sessions or any(t["total"] is None for t in tokens)
            or sum(t["total"] for t in tokens) != want):
        notes.append(
            "run %s: its sessions' tokens do not add up to the ledger row "
            "%s (%s tokens), so the row is one job" % (
                row["step"], row["id"], row["tokens"] or "no"))
        return None
    jobs = []
    for session, counted in zip(sessions, tokens):
        role = SESSION_ROLES.get(session["role"]) or foreman_role(
            mode, row.get("notes", ""))
        jobs.append(Job(
            when=row["dispatched"], step=base.ledger_step(row), role=role,
            model=canonical(session["model"]), agent=row["agent"],
            pool=pool_label(row["agent"], session["model"],
                            row["dispatched"]), tokens=counted,
            list_usd=session.get("cost_usd"),
            rounds=(base.as_int(row.get("rounds", ""))
                    if role == "worker" else None)))
    return jobs


def jobs_of(ledger, runs, notes):
    jobs = []
    for row in ledger:
        found = FOREMAN_NOTE.match(row.get("notes", ""))
        if not found:
            jobs.append(row_job(row, row_role(row)))
            continue
        mode = found.group(1)
        run = runs.get(row["step"])
        split = None if run is None else session_jobs(row, mode, run, notes)
        jobs.extend(split or [row_job(row, foreman_role(
            mode, row.get("notes", "")))])
    return jobs


def convert_jobs(jobs, readings):
    """Sets each job's pct and returns {pool: quota_share's windows}."""
    rates = {}
    for pool in quota_share.POOLS:
        resets, found = readings.get(pool, (None, []))
        mine = [j for j in jobs if j.pool == pool]
        _, windows = quota_share.convert(
            [(j.step, j.tokens["total"], j.when) for j in mine], resets, found)
        rates[pool] = windows
        for job in mine:
            job.pct = quota_share.job_pct(
                job.tokens["total"], job.when, resets, windows)
    return rates


def recent_jobs(ledger, runs, readings, now, days, notes):
    """The jobs dispatched in the `days` before `now`, each with its pct of
    its pool's week (the week is shared among every row, whatever the window
    asked for)."""
    jobs = jobs_of(ledger, runs, notes)
    convert_jobs(jobs, readings)
    since = (now - datetime.timedelta(days=days)).strftime(
        "%Y-%m-%dT%H:%M:%SZ")
    return [j for j in jobs if in_window(j.when, since, None)]


def in_window(when, since, until):
    if since is None and until is None:
        return True
    try:
        at = base.parse_time(when)
    except ValueError:
        return False
    return ((since is None or at >= base.parse_time(since))
            and (until is None or at < base.parse_time(until)))


def total_of(values):
    known = [v for v in values if v is not None]
    return sum(known) if known else None


def new_cell(role, model):
    return {
        "role": role, "model": model,
        "answered": model not in ALIASES and model != base.NO_MODEL,
        "jobs": 0, "tokens": {key: None for key in TOKEN_KEYS},
        "unmeasured": {"tokens": 0, "breakdown": 0}, "pools": {},
        "usd": None, "list_usd": None, "outcomes": {}}


def add_job(cell, job, merged):
    cell["jobs"] += 1
    for key in TOKEN_KEYS:
        cell["tokens"][key] = total_of([cell["tokens"][key],
                                        job.tokens[key]])
    cell["unmeasured"]["tokens"] += job.tokens["total"] is None
    cell["unmeasured"]["breakdown"] += any(
        job.tokens[k] is None for k in ("input", "output"))
    pool = cell["pools"].setdefault(job.pool, {
        "jobs": 0, "tokens": None, "pct": None, "unconverted": 0})
    pool["jobs"] += 1
    pool["tokens"] = total_of([pool["tokens"], job.tokens["total"]])
    if job.pool in quota_share.POOLS:
        if job.pct is None:
            pool["unconverted"] += 1
        else:
            pool["pct"] = (pool["pct"] or 0.0) + job.pct
    if is_paid(job.pool):
        usd = cell["usd"] or {"total": None, "unmeasured": 0}
        usd["total"] = total_of([usd["total"], job.usd])
        usd["unmeasured"] += job.usd is None
        cell["usd"] = usd
    cell["list_usd"] = total_of([cell["list_usd"], job.list_usd])
    if job.role == "worker":
        outcomes = cell["outcomes"]
        for key in ("merged", "not_merged", "no_step",
                    "fix_rounds_unmeasured"):
            outcomes.setdefault(key, 0)
        outcomes.setdefault("fix_rounds", None)
        if job.step is None:
            outcomes["no_step"] += 1
        elif job.step in merged:
            outcomes["merged"] += 1
        else:
            outcomes["not_merged"] += 1
        outcomes["fix_rounds"] = total_of([outcomes["fix_rounds"],
                                           job.rounds])
        outcomes["fix_rounds_unmeasured"] += job.rounds is None


def add_findings(cells, findings, since, until):
    """The findings of the window, by severity, on the reviewer's cell."""
    for row in findings:
        severity = row["severity"].strip().lower()
        if severity == "none" or not in_window(row["date"], since, until):
            continue
        model = finding_model(row["reviewer"])
        outcomes = cells.setdefault(
            ("review", model), new_cell("review", model))["outcomes"]
        outcomes.setdefault("findings", {})
        outcomes.setdefault("fixed", {})
        outcomes["findings"][severity] = (
            outcomes["findings"].get(severity, 0) + 1)
        if base.outcome_kind(row["outcome"]) == "fixed":
            outcomes["fixed"][severity] = (
                outcomes["fixed"].get(severity, 0) + 1)


def role_order(cell):
    order = ROLES + OTHER_ROLES
    role = cell["role"]
    return (order.index(role) if role in order else len(order),
            cell["model"])


def draw_of(mine, paid):
    """What a step's jobs in one pool drew (percent, or dollars if `paid`),
    or None if one of them has no figure."""
    figures = [j.usd if paid else j.pct for j in mine]
    return None if None in figures else sum(figures)


def role_costs(jobs, merged):
    """What each model drew from each pool, per role, for each merged step.

    One entry per (role, model, pool) that a merged step's job drew: `steps`
    the merged steps that drew it, `unmeasured` those with a job left out of
    the figure (as in `per_merged_step`, kept out of the mean), `per_step` the
    mean over the measured ones (None if there is none) and `unit`, "pct" of
    the pool's week or "usd". A step that did not merge is not counted: the
    cost of a step that merged is what a pick can expect to pay for another.
    Free and local models draw no pool and are not listed.
    """
    draws = {}
    for job in jobs:
        if job.step in merged and job.pool != UNPOOLED:
            draws.setdefault((job.role, job.model, job.pool), {}
                             ).setdefault(job.step, []).append(job)
    costs = []
    for (role, model, pool), steps in sorted(
            draws.items(), key=lambda item: (
                role_order({"role": item[0][0], "model": item[0][1]}),
                item[0][2])):
        paid = is_paid(pool)
        figures = [draw_of(mine, paid) for mine in steps.values()]
        known = [f for f in figures if f is not None]
        costs.append({
            "role": role, "model": model, "pool": pool,
            "unit": "usd" if paid else "pct", "steps": len(figures),
            "unmeasured": len(figures) - len(known),
            "per_step": sum(known) / len(known) if known else None})
    return costs


def per_merged_step(jobs, merged):
    """What the merged steps drew of each pool, for a demand forecast.

    A step is "measured" in a pool when each of its jobs there has a figure
    (a percent, or dollars): one with a job left out would be understated, so
    it is left out of the total and of the means and counted as unmeasured.
    A merged step that drew nothing from a pool counts as zero in
    `per_merged_step`, which is what the next step is expected to draw.
    `jobs` are the jobs of the steps to count, those of the window and the
    earlier jobs of its steps.
    """
    steps = sorted({j.step for j in jobs if j.step in merged},
                   key=base.step_key)
    pools = {}
    for label in sorted({j.pool for j in jobs if j.step in merged}):
        if label == UNPOOLED:
            continue
        paid = is_paid(label)
        drew = measured = unmeasured = 0
        total = 0.0
        for step in steps:
            mine = [j for j in jobs if j.step == step and j.pool == label]
            if not mine:
                continue
            drew += 1
            figure = draw_of(mine, paid)
            if figure is None:
                unmeasured += 1
            else:
                measured += 1
                total += figure
        pools[label] = {
            "unit": "usd" if paid else "pct", "drew": drew,
            "unmeasured": unmeasured, "total": total if measured else None,
            "per_drawing_step": total / measured if measured else None,
            "per_merged_step": (total / (len(steps) - unmeasured)
                                if measured else None)}
    return {"count": len(steps), "steps": steps, "pools": pools}


def build(ledger, findings, runs, readings, merged, since=None, until=None,
          notes=()):
    """The cost data: {"window", "cells", "rates", "per_merged_step",
    "role_costs", "notes", "sources"}.

    `ledger` and `findings` are the parsed rows, `runs` {run directory name:
    tokens.json}, `readings` dashboard.week_readings's {pool: (resets,
    readings)} and `merged` the merged steps. Only the jobs and findings
    inside [since, until) are listed; the week's rate does not depend on the
    window (quota_share.convert is given every row). A merged step with a
    job in the window is counted in `per_merged_step` with its jobs from
    before `until`, so a step that began before the window is not
    understated and a job after its end is not counted. `role_costs` is
    like `rates` independent of the window: every job before `until`, since a
    model's cost for a merged step is a property of the model, and the more
    steps it is measured over the better.
    """
    notes = list(notes)
    jobs = jobs_of(ledger, runs, notes)
    rates = convert_jobs(jobs, readings)
    shown = [j for j in jobs if in_window(j.when, since, until)]
    cells = {}
    for job in shown:
        add_job(cells.setdefault((job.role, job.model),
                                 new_cell(job.role, job.model)), job, merged)
    add_findings(cells, findings, since, until)
    active = {job.step for job in shown}
    return {
        "window": {"since": since, "until": until},
        "cells": sorted(cells.values(), key=role_order),
        "rates": rates,
        "per_merged_step": per_merged_step(
            [job for job in jobs
             if job.step in active and in_window(job.when, None, until)],
            merged),
        "role_costs": role_costs(
            [job for job in jobs if in_window(job.when, None, until)],
            merged),
        "notes": notes + DATA_NOTES, "sources": SOURCES}


def spent_points(pool, readings, now):
    """The pool's spending in its window: [{"when", "used_pct"}], oldest
    first, from the window's start (0) through the meter readings to the
    current reading. [] where the pool has no reading or no window."""
    if pool.get("used_pct") is None or not pool.get("window_start"):
        return []
    start = base.parse_time(pool["window_start"])
    # A reading after the reset belongs to the next window.
    end = (min(now, base.parse_time(pool["resets"]))
           if pool.get("resets") else now)
    read_at = (min(base.parse_time(pool["read_at"]), end)
               if pool.get("read_at") else end)
    points = {}
    for reading in readings:
        when = base.parse_time(reading["when"])
        if start <= when <= end and reading["actual"] is not None:
            points[when] = reading["actual"]
    if read_at >= start:
        points[read_at] = pool["used_pct"]
    if not points:
        return []
    if min(points) > start:
        points[start] = 0.0
    return [{"when": base.fmt(when), "used_pct": points[when]}
            for when in sorted(points)]


def price_curve(pool, entry, now, queue_steps, merge_rate, drawn):
    """The pool's price at equal steps from `now` to its reset, holding the
    points left at the reading; [] where it has no price or has reset."""
    if entry["price"] is None or not entry["days_to_reset"]:
        return []
    resets = base.parse_time(pool["resets"])
    curve = []
    for step in range(CURVE_SAMPLES + 1):
        when = now + (resets - now) * step / CURVE_SAMPLES
        sample = pool_price.subscription_entry(
            pool, when, queue_steps, merge_rate, drawn)
        curve.append({"when": base.fmt(when), "price": sample["price"]})
    return curve


def reserve_curve(entry, now):
    """The reserve at equal steps from `now` to the entry's reset, falling to
    0 there; [] for a pool with no reading or whose window has ended."""
    if entry["reserve_pct"] is None:
        return []
    resets = base.parse_time(entry["resets"])
    return [{"when": base.fmt(when),
             "reserve_pct": cost_reserve.reserve_at(entry, when)}
            for when in (now + (resets - now) * step / CURVE_SAMPLES
                         for step in range(CURVE_SAMPLES + 1))]


def spend_forecast(reserve, spent, now):
    """cost_reserve.forecast at the pool's recent spend rate, or None where
    there is no rate or nothing to forecast."""
    rate = cost_reserve.burn_rate(spent, now)
    if rate is None:
        return None
    return cost_reserve.forecast(reserve, rate, now)


def pool_plan(pool, entry, readings, now, queue_steps, merge_rate, drawn,
              reserve):
    """One pool against its target line: where it stands, where the queue's
    demand takes it by the reset, and what a point costs on the way."""
    elapsed = base.elapsed_pct(pool, now)
    used = pool.get("used_pct")
    demand = entry["demand_pct"]
    spent = spent_points(pool, readings, now)
    windowed = pool.get("window_start") and pool.get("resets")
    start = end = None
    if windowed:
        start = base.fmt(base.parse_time(pool["window_start"]))
        end = base.fmt(base.parse_time(pool["resets"]))
    return {
        "pool": pool["name"], "kind": pool["kind"], "status": pool["status"],
        "window_start": start, "resets": end, "used_pct": used,
        "read_at": pool.get("read_at"), "elapsed_pct": elapsed,
        "gap_pct": None if used is None or elapsed is None
        else used - elapsed,
        "spent": spent,
        "target": [{"when": start, "pct": 0.0}, {"when": end, "pct": 100.0}]
        if windowed else [],
        "forecast_pct": None if demand is None or used is None
        else used + demand,
        "demand_pct": demand, "steps_by_reset": entry["steps_by_reset"],
        "remaining_pct": entry["remaining_pct"],
        "days_to_reset": entry["days_to_reset"], "price": entry["price"],
        "unit": entry["unit"], "reason": entry["reason"],
        "curve": price_curve(pool, entry, now, queue_steps, merge_rate,
                             drawn),
        "reserve": reserve, "reserve_curve": reserve_curve(reserve, now),
        "spend_forecast": spend_forecast(reserve, spent, now)}


def blocked_why(model, avail, now, stopped, deciding=True):
    """Why `pick` would pass over `model`, or None; `deciding` is whether
    the role is a deciding reviewer's."""
    blocked = avail.blocking(model, now, deciding)
    if blocked is not None:
        return model_chain.describe_mark(*blocked)
    pool = base.stopped_pool(stopped, model)
    if pool is not None:
        return "pool %s is %s" % (pool["name"], pool["status"])
    return None


def entry_pool(entry):
    """(model, pool) a chain entry draws: the model as the jobs name it and
    the pool of the backend foreman runs the entry on."""
    parsed = model_chain.parse_entry(entry)
    return (canonical(parsed.model),
            pool_label(BACKEND_AGENTS[parsed.backend], parsed.model))


def entry_facts(entry, role, kind, prices, costs, ends=None):
    """What a pick weighs for one entry of `role`'s chain: the pool it draws,
    the pool's price, whether the pool has a surplus, the cost of a merged
    step there and the provider's kind.

    `kind` is the provider's kind in the chain file, `prices` pool_price's
    entries by label and `costs` role_costs' by (role, model, pool). A figure
    that cannot be had is None with `*_why` saying why; none is a guess.
    `surplus` is whether the pool's demand before its reset leaves points of
    it unspent, which would expire (F965, Main 431): its load (demand over
    what is left) at most 1. An exhausted pool has none; a pool with no
    load, or no pool, says nothing (None). `window_end` is when the pool's
    window ends (`ends`, {pool: resets}), None where it is unknown: a tie
    of losses goes to the window that ends first (pick_cost).
    """
    model, label = entry_pool(entry)
    facts = {
        "pool": label, "price": None, "price_unit": None, "price_why": None,
        "per_merge": None, "per_merge_unit": None, "per_merge_why": None,
        "merged_steps": 0, "surplus": None, "kind": kind,
        "window_end": (ends or {}).get(label)}
    if label == UNPOOLED:
        if kind in UNMETERED_KINDS:
            facts.update(
                price=0.0, price_unit=pool_price.UNIT_PP, per_merge=0.0,
                per_merge_unit=COST_PP,
                price_why="a %s model draws no weekly pool" % kind)
        else:
            facts.update(
                price_why="billed per token with no pool or meter "
                "configured for it",
                per_merge_why="a paid model with no pool has no recorded "
                "cost to read")
        return facts
    found = prices.get(label)
    if found is None:
        facts["price_why"] = "the plan has no price for %s" % label
    else:
        facts.update(price=found["price"], price_unit=found["unit"],
                     price_why=found["reason"] if found["price"] is None
                     else None)
        load = found.get("load")
        if isinstance(load, (int, float)) and not isinstance(load, bool):
            facts["surplus"] = load <= 1.0
        elif found.get("remaining_pct") == 0:
            facts["surplus"] = False
    work = CHAIN_WORK.get(role)
    cost = costs.get((work, model, label))
    if work is None:
        facts["per_merge_why"] = "no job role measures the work of %s" % role
    elif cost is None:
        facts["per_merge_why"] = ("no merged step has used %s in the %s role"
                                  % (model, work))
    elif cost["per_step"] is None:
        facts["per_merge_why"] = (
            "no figure: every merged step of %s has a job without one" % model)
    else:
        facts.update(
            per_merge=cost["per_step"],
            per_merge_unit=COST_USD if cost["unit"] == "usd" else COST_PP,
            merged_steps=cost["steps"] - cost["unmeasured"])
    return facts


def chain_facts(chains, prices, role_costs, ends=None):
    """{role: {entry: entry_facts}} for every entry of every chain; `ends`
    is {pool: resets}."""
    costs = {(c["role"], c["model"], c["pool"]): c for c in role_costs}
    return {
        role: {entry: entry_facts(entry, role, model_chain.provider_kind(
            chains, model_chain.provider_of(entry)), prices, costs, ends)
               for entry in chain.models}
        for role, chain in chains.roles.items()}


def role_picks(chains, avail, now, pools, prices, facts):
    """For each role with a chain, the model `pick` would answer and the pool
    it draws, with the models passed over and why, and every candidate's
    figures (pick_cost.row_of). Admission's refusals, which `pick` asks
    for, are not in the plan."""
    stopped = {p["provider"]: p for p in pools if p.get("provider")}
    picks = []
    for role in model_chain.ROLES:
        chain = chains.roles.get(role)
        if chain is None:
            continue
        skipped = []
        candidates = []
        tiers = dict(zip(chain.models, chain.tiers or ()))
        deciding = role in model_chain.DECIDING_ROLES
        for model in chain.models:
            why = blocked_why(model, avail, now, stopped, deciding)
            if why is None:
                candidates.append(pick_cost.Candidate(
                    model, tiers.get(model), facts.get(role, {}).get(model)))
            else:
                skipped.append({"model": model, "why": why})
        choice = pick_cost.choose(candidates, chain.tier_penalty)
        pick = {"role": role, "model": choice.entry, "pool": None,
                "unit": None, "price": None, "cost": None,
                "skipped": skipped, "candidates": choice.rows,
                "why": choice.why if choice.entry else
                "every model in the chain is blocked"}
        if choice.entry:
            pick["pool"] = entry_pool(choice.entry)[1]
            pick["cost"] = next(r["cost"] for r in choice.rows
                                if r["entry"] == choice.entry)
            entry = prices.get(pick["pool"])
            if entry is not None:
                pick.update(price=entry["price"], unit=entry["unit"])
        picks.append(pick)
    return picks


def plan(pools, now, readings, queue_steps, merge_rate, drawn, chains, avail,
         notes=(), role_costs=(), jobs=(), busy=None):
    """The cost model laid out for a person: {"now", "sources", "forecast",
    "pools", "free_pools", "facts", "picks", "notes"}.

    `pools` are state.json's pool rows, `readings` dashboard.week_readings's
    {pool: (resets, readings)}, `chains` and `avail` the model chains and
    their availability marks (None `chains` leaves `picks` and `facts`
    empty), `role_costs` that of `build`; `jobs` are `recent_jobs`', for the
    points per review and per job, and `busy` `free_pool_busy`'s rows (None:
    none); the rest is `pool_price.price`'s. Only the weekly and monthly
    pools are planned: the others cap use and carry no price. Each pool
    carries its `reserve` (cost_reserve.reserve), the `reserve_curve` to its
    reset and the `spend_forecast`. `facts` is what `model_chain.py pick`
    reads from the dashboard's state: for each role, each entry's pool, price
    and cost.
    """
    priced = pool_price.price(pools, now, queue_steps, merge_rate, drawn)
    prices = {e["label"]: e for e in priced["pools"]}
    planned = [
        pool_plan(pool, prices[pool["name"]],
                  readings.get(pool["name"], (None, []))[1], now,
                  queue_steps, merge_rate, drawn,
                  cost_reserve.reserve(
                      pool, now, queue_steps, merge_rate,
                      cost_reserve.review_points(jobs, pool["name"]),
                      cost_reserve.job_points(jobs, pool["name"])))
        for pool in pools if pool["kind"] in pool_price.PRICED_KINDS]
    ends = {p["name"]: p["resets"] for p in pools
            if isinstance(p.get("resets"), str) and p["resets"]}
    facts = {} if chains is None else chain_facts(
        chains, prices, role_costs, ends)
    return {
        "now": base.fmt(now), "sources": PLAN_SOURCES,
        "forecast": priced["forecast"], "pools": planned, "facts": facts,
        "free_pools": [] if busy is None else busy,
        "picks": [] if chains is None else role_picks(
            chains, avail, now, pools, prices, facts),
        "notes": list(dict.fromkeys(
            PLAN_NOTES[:1] + list(notes) + PLAN_NOTES[1:]))}


def tokens_text(tokens, unmeasured=None):
    """A cell's tokens: the total and its in/out/cache, and how many jobs
    each sum leaves out. `unmeasured` is the cell's count of jobs without a
    total and of jobs without an input or output."""
    if tokens["total"] is None:
        return "unmeasured"
    left = unmeasured or {"tokens": 0, "breakdown": 0}
    cache = total_of([tokens["cache_read"], tokens["cache_creation"]])
    parts = ["?" if v is None else str(v)
             for v in (tokens["input"], tokens["output"], cache)]
    unknown = all(p == "?" for p in parts)
    says = ["%d (%s)" % (tokens["total"],
                         "unmeasured" if unknown else "/".join(parts))]
    if left["tokens"]:
        says.append("(+%d unmeasured)" % left["tokens"])
    if left["breakdown"] and not unknown:
        says.append("(+%d without a breakdown)" % left["breakdown"])
    return " ".join(says)


def pools_text(pools):
    return "; ".join(
        ("%s %s" % (name, quota_share.cell_text(pool)))
        if name in quota_share.POOLS else name
        for name, pool in pools.items()) or "-"


def usd_text(usd):
    if usd is None:
        return "-"
    if usd["total"] is None:
        return "unmeasured"
    left = usd["unmeasured"]
    return "$%.2f%s" % (usd["total"], " (+%d unmeasured)" % left if left
                        else "")


def counts_text(counts):
    return ", ".join("%s %d" % (name, counts[name])
                     for name in SEVERITIES if name in counts) or "none"


def outcomes_text(outcomes):
    parts = []
    if "merged" in outcomes:
        parts.append("merged %d, not merged %d" % (outcomes["merged"],
                                                   outcomes["not_merged"]))
        if outcomes["no_step"]:
            parts.append("%d without a step" % outcomes["no_step"])
        rounds = outcomes["fix_rounds"]
        left = outcomes["fix_rounds_unmeasured"]
        parts.append("fix rounds " + ("unmeasured" if rounds is None else
                                      "%d%s" % (rounds, " (+%d unmeasured)"
                                                % left if left else "")))
    if "findings" in outcomes:
        parts.append("findings %s; fixed %s" % (
            counts_text(outcomes["findings"]), counts_text(outcomes["fixed"])))
    return "; ".join(parts) or "-"


def render_text(data):
    """The table of cells, what each pool's merged steps drew and the notes."""
    header = ("Role", "Model", "Jobs", "Tokens (in/out/cache)", "% of week",
              "$ paid", "Outcomes")
    rows = [header]
    for cell in data["cells"]:
        rows.append((
            cell["role"],
            cell["model"] + (" (alias)" if cell["model"] in ALIASES else ""),
            str(cell["jobs"]),
            tokens_text(cell["tokens"], cell["unmeasured"]),
            pools_text(cell["pools"]), usd_text(cell["usd"]),
            outcomes_text(cell["outcomes"])))
    widths = [max(len(r[i]) for r in rows) for i in range(len(header))]
    lines = ["  ".join(c.ljust(w) for c, w in zip(r, widths)).rstrip()
             for r in rows]
    window = data["window"]
    lines.insert(0, "window: %s to %s" % (window["since"] or "the start",
                                          window["until"] or "now"))
    per = data["per_merged_step"]
    lines += ["", "Per merged step (%d merged steps in the window):"
              % per["count"]]
    for name, pool in per["pools"].items():
        unit = "$" if pool["unit"] == "usd" else "%"
        mean = pool["per_merged_step"]
        lines.append("  %s: %s per merged step, drawn by %d steps (%d "
                     "unmeasured)" % (
                         name, "unmeasured" if mean is None else
                         ("$%.2f" % mean if unit == "$" else
                          quota_share.number_text(mean) + "%"),
                         pool["drew"], pool["unmeasured"]))
    lines += [""] + ["- " + note for note in data["notes"]]
    return "\n".join(lines) + "\n"


def load_runs(directory, notes):
    """{run directory name: tokens.json}; an unreadable run is a note."""
    runs = {}
    if not os.path.isdir(directory):
        return runs
    for name in sorted(os.listdir(directory)):
        path = os.path.join(directory, name, "tokens.json")
        if not os.path.isfile(path):
            continue
        try:
            runs[name] = lanes.load_json(path, {})
        except ValueError as e:
            notes.append("%s: %s" % (path, e))
    return runs


def load_chains(chains_path, availability_path, environ=None):
    """(chains, availability); raises model_chain.ChainError if the chain
    file or the availability file cannot be read. `environ` names the HOME
    whose default chain file may be missing."""
    return (model_chain.load_chains(chains_path, environ),
            model_chain.Availability(availability_path))


def demand(ledger, runs, readings, merged, now, days, readme, notes=()):
    """(queue steps left, merged steps a day, the points each pool gives per
    merged step, notes, role costs): what the price, the forecast and the
    pick are made from; the role costs are `build`'s.

    The merge rate and the draw are measured over the `days` before `now`.
    `readme` is (path, text) of the plan's README, text None if it could not
    be read, so that the queue is unknown and a note says so.
    """
    since = (now - datetime.timedelta(days=days)).strftime(
        "%Y-%m-%dT%H:%M:%SZ")
    data = build(ledger, [], runs, readings, merged, since,
                 now.strftime("%Y-%m-%dT%H:%M:%SZ"), notes)
    notes = [n for n in data["notes"] if n not in DATA_NOTES]
    count = data["per_merged_step"]["count"]
    if not count:
        notes.append("no step merged in the last %g days, so no demand is "
                     "forecast" % days)
    path, text = readme
    queue = None
    if text is None:
        notes.append("the queue could not be read from %s" % path)
    else:
        queue = pool_price.queue_steps_left(text)
        if queue is None:
            notes.append("%s has no Queue section, so no demand is forecast"
                         % path)
    return (queue, count / days, data["per_merged_step"]["pools"], notes,
            data["role_costs"])


def free_pool_busy(ledger, now):
    """How busy each free, rate-limited pool was in the last BUSY_HOURS hours.

    One entry per FREE_RATE_LIMITED provider: {"provider", "hours", "jobs",
    "idle_hours"}, `hours` the hourly bins [{"start", "jobs", "tokens"}] from
    BUSY_HOURS before the end of the hour of `now` to that end. A job is a
    ledger row whose model is of the provider, in the hour it was dispatched;
    a row with only a date has no hour and is left out. Work the ledger does
    not record (cf_daily.sh) is not counted.
    """
    end = now.replace(minute=0, second=0, microsecond=0) + HOUR
    start = end - BUSY_HOURS * HOUR
    pools = {name: [{"start": base.fmt(start + k * HOUR), "jobs": 0,
                     "tokens": 0} for k in range(BUSY_HOURS)]
             for name in FREE_RATE_LIMITED}
    for row in ledger:
        provider = row["model"].split("/", 1)[0].strip().lower()
        if provider not in pools or "T" not in row["dispatched"]:
            continue
        slot = (base.parse_time(row["dispatched"]) - start) // HOUR
        if 0 <= slot < BUSY_HOURS:
            pools[provider][slot]["jobs"] += 1
            pools[provider][slot]["tokens"] += base.as_int(
                row.get("tokens", "")) or 0
    return [{"provider": name, "hours": hours,
             "jobs": sum(h["jobs"] for h in hours),
             "idle_hours": sum(1 for h in hours if not h["jobs"])}
            for name, hours in pools.items()]
