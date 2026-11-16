# SPDX-License-Identifier: MIT
"""A step's share of a pool's weekly quota, from the ledger and the meter.

The one conversion behind the dashboard's cost panel ("% of week"), its
quota panel and harness_report.py: the meter says how many percent of a
pool's week were spent, the ledger says how many tokens were logged in that
week, so a row's percent is its tokens times the week's percent per token.
The functions here take plain values (ledger rows, readings, a reset time)
and read no file; dashboard.py finds the readings.
"""

import datetime
import re

import dashboard_lanes as lanes
import model_chain

CLAUDE_WEEK = "Claude week"
GEMINI_WEEK = "Gemini week"
AGY_CLAUDE_WEEK = "agy Claude/GPT week"
GO_WEEK = "OpenCode Go week"
# In the order of dashboard_lanes.POOL_ORDER, Go last, with the Argon week,
# which POOL_ORDER no longer lists, right after the Gemini week (the harness
# report's column order). The Argon week keeps the agy Argon rows dispatched
# before ARGON_IN_GEMINI_SINCE. Each is a pool of the usage meters with its
# own weekly figure, so each is converted on its own.
POOLS = (CLAUDE_WEEK, GEMINI_WEEK, lanes.ARGON_WEEK, AGY_CLAUDE_WEEK,
         GO_WEEK)

# The OpenCode providers billed per token, which draw no weekly pool: the
# Anthropic credit (tools/agents/testdata/pools.example.toml) and russ's
# Google key. Main's instruction for the OpenCode CLI (2026-10-24): "never an
# `anthropic/*` or `google/*` model through it".
PAID_PROVIDERS = ("anthropic", "google")
# A provider billed per token that has its own prepaid balance (a credit pool
# with meter = "deepseek_balance"): its jobs draw that pool, but it is listed
# in the price only when the config has the pool, so it is not above.
CREDIT_PROVIDERS = ("deepseek",)
PAID_PREFIX = "paid:"

# The day agy's /usage was first read without its Gemini 4 Argon group, Argon
# drawing Gemini Models (F536, filed 2026-11-05; Main 546): an Argon row
# dispatched before it drew the Argon week, one on or after it the Gemini
# week.
ARGON_IN_GEMINI_SINCE = "2026-11-05"

CLAUDE_PLAN_MODEL = re.compile(r"claude-|haiku|sonnet|opus")
# agy's "Claude and GPT" group (dashboard_lanes.parse_agy_usage).
AGY_CLAUDE_MODEL = re.compile(r"claude-|gpt")


def pool_of(row):
    """The pool whose weekly meter a ledger row's tokens came out of, or None.

    An `agy` row draws one of agy's pools by its model: the Gemini models,
    the Claude and GPT group, or Argon, which drew its own week until
    ARGON_IN_GEMINI_SINCE and the Gemini week since (by the row's
    `dispatched` day; a row with none draws the Gemini week). Any other
    model named with a provider prefix ran through OpenCode: `opencode-go/`
    is the Go plan, and the rest (the paid credit, a free tier or a local
    server) has no weekly pool. A bare Claude model ran on the Claude plan.
    """
    model = row["model"].strip().lower()
    if row["agent"] == "agy":
        day = (row.get("dispatched") or "")[:10]
        if "argon" in model and day and day < ARGON_IN_GEMINI_SINCE:
            return lanes.ARGON_WEEK
        if model.startswith("gemini"):
            return GEMINI_WEEK
        if AGY_CLAUDE_MODEL.match(model):
            return AGY_CLAUDE_WEEK
        return None
    if model.startswith(model_chain.GO_PROVIDER + "/"):
        return GO_WEEK
    if "/" not in model and CLAUDE_PLAN_MODEL.match(model):
        return CLAUDE_WEEK
    return None


def paid_label(provider):
    """The name cost_model and pool_price give a paid provider's use."""
    return PAID_PREFIX + provider


def window_of(when, resets):
    """The index of the weekly window containing `when`, or None.

    0 is the window that ends at `resets`; a larger index is that many weeks
    earlier. A time with no offset, such as a ledger's bare date, is UTC; one
    with an offset is placed by its UTC instant.
    """
    try:
        at = lanes.parse_iso_datetime(when)
        if at.tzinfo is None:
            at = at.replace(tzinfo=datetime.timezone.utc)
        at = at.astimezone(datetime.timezone.utc)
        return lanes.week_window(at.strftime("%Y-%m-%dT%H:%M:%SZ"), resets)
    except ValueError:
        return None


def window_end(resets, index):
    """The reset time that ends window `index`, as an ISO UTC time."""
    end = lanes.parse_iso_datetime(resets) - index * lanes.WEEK
    return end.astimezone(datetime.timezone.utc).strftime(
        "%Y-%m-%dT%H:%M:%SZ")


def pct_of(tokens, pct_per_mtok):
    """The percent of a week that `tokens` drew at `pct_per_mtok`."""
    return tokens * pct_per_mtok / 1e6


def job_pct(tokens, when, resets, windows):
    """The percent of its week a job of `tokens` dispatched at `when` drew.

    `windows` are `convert`'s for the job's pool. The figure is the one
    `convert` gives a step: the tokens times the percent per token of the
    window the job fell in. None where `convert` leaves a row unconverted:
    no tokens, no reset time, no usable time, or a window with no reading.
    """
    if tokens is None or resets is None:
        return None
    week = window_of(when, resets)
    rate = next((w["pct_per_mtok"] for w in windows if w["index"] == week),
                None)
    return None if rate is None else pct_of(tokens, rate)


def convert(placed, resets, readings):
    """(per step, per window) shares of one pool's weekly meter.

    `placed` is [(step, tokens, dispatched)] for the rows that draw the
    pool (`tokens` None where the ledger recorded none), `resets` the time
    one window ends (None if no reading says), `readings` the meter's
    [{"when", "actual"}]. Each window's peak reading is shared among the
    tokens of every row dispatched in it, whatever step they belong to, so a
    step's percent is its tokens times the window's percent per token. A row
    without tokens or a time, in a window with no reading, or with no reset
    time known is counted as unconverted and adds nothing.

    Per step: "pct" (None if nothing was converted), "unconverted" rows and
    "week", the newest window of its rows. Per window, the oldest first:
    "index", "resets" (its end), "peak_pct", "tokens" and "pct_per_mtok"
    (None if there is no peak or no token).
    """
    weeks = [None if resets is None else window_of(when, resets)
             for _, _, when in placed]
    tokens_in = {}
    for (_, tokens, _), week in zip(placed, weeks):
        if week is not None:
            tokens_in[week] = tokens_in.get(week, 0) + (tokens or 0)
    windows = {}
    # Window 0 ends at `resets`; window k ended k weeks earlier, so the
    # oldest has the largest index.
    for week, total in sorted(tokens_in.items(), reverse=True):
        peak = lanes.window_peak(readings, resets, week)
        windows[week] = {
            "index": week, "resets": window_end(resets, week),
            "peak_pct": peak, "tokens": total,
            "pct_per_mtok": (None if peak is None or total == 0
                             else 1e6 * peak / total)}
    steps = {}
    for (step, tokens, _), week in zip(placed, weeks):
        if step is None:
            continue
        spend = steps.setdefault(
            step, {"pct": None, "unconverted": 0, "week": None})
        known = windows.get(week, {}).get("pct_per_mtok")
        if tokens is None or known is None:
            spend["unconverted"] += 1
        else:
            spend["pct"] = (spend["pct"] or 0.0) + pct_of(tokens, known)
        if week is not None and (
                spend["week"] is None or week < spend["week"]):
            spend["week"] = week
    return steps, list(windows.values())


def weekly(steps, windows, merged):
    """The windows with the merged steps that ended in each, for a chart.

    A step belongs to the newest window of its rows. A step is measured if
    all its rows converted and unmeasured otherwise: a step with a row left
    out would be understated, so it stays out of the mean.
    """
    out = []
    for window in windows:
        ended = [steps[step] for step in merged
                 if step in steps and steps[step]["week"] == window["index"]]
        measured = [s["pct"] for s in ended
                    if s["pct"] is not None and s["unconverted"] == 0]
        out.append(dict(
            window, measured=len(measured),
            unmeasured=len(ended) - len(measured),
            mean_pct=sum(measured) / len(measured) if measured else None))
    return out


def number_text(value):
    """A percent with one decimal, or two digits where it is under 1.

    A step's share of a week is often a few hundredths of a percent, which
    one decimal would print as a measured 0.0.
    """
    return "%.1f" % value if value >= 1 else "%.2g" % value


def cell_text(cell, unit=""):
    """A step's figure in one pool: 12.0, 12.0 (+1 row unmeasured), unmeasured.

    `cell` is a step's entry of `convert`. A step with a row left out is
    given the part that converted and says how many rows did not.
    """
    if cell["pct"] is None:
        return "unmeasured"
    left = cell["unconverted"]
    return "%s%s%s" % (number_text(cell["pct"]), unit, (
        " (+%d row%s unmeasured)" % (left, "" if left == 1 else "s")
        if left else ""))
