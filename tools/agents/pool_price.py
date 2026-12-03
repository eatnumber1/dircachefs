# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""What one more unit of use costs in each pool now, in one unit.

    cost_model.py price [--days N] [--state FILE] [--json]

The unit is the pool-point: one percent of a weekly pool's allowance. A
subscription pool's price is the share of what is left of it that the demand
forecast before its reset will take, so it falls to zero at the reset
(use-it-or-lose-it) and is at most 1, the price of replacing the point on the
paid API. A paid API dollar keeps its dollar price, converted at the exchange
rate the Anthropic credit's budget gives. The functions take plain values and
read no file; cost_model.py finds them. See README.md in this directory,
"cost_model", for the formula and its reasoning.
"""

import datetime
import os
import sys

# python3 -I does not put the script's directory on sys.path.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dashboard_base as base  # noqa: E402
import quota_share  # noqa: E402

DAY = datetime.timedelta(days=1)
# A meter reads percents of its window's allowance, so a pool holds 100
# points (dashboard.judge_window: "used >= 100" is exhausted).
POOL_POINTS = 100.0
# The pools are budgeted a week at a time (docs/plan/process.md, "Spend each
# subscription fully"; dashboard_base.DEFAULT_WINDOW_DAYS["weekly"]), so the
# credit is turned into a weekly figure before it is compared with them.
POOL_WEEK_DAYS = base.DEFAULT_WINDOW_DAYS["weekly"]
# The merge rate and the draw per merged step are measured over the last
# week by default: the length of the pools they are priced against.
DEFAULT_WINDOW_DAYS = POOL_WEEK_DAYS
# The most a pool-point costs: the paid replacement of the point. The
# exchange rate makes a point worth a point's share of the credit's weekly
# budget, so the replacement of a point is 1.
REPLACEMENT_PRICE = 1.0
PRICED_KINDS = ("weekly", "monthly")
UNIT_PP = "pp per pp"
UNIT_USD = "pp per usd"
NOTES = [
    "price = min(1, demand before the reset / points left); demand = "
    "min(queue steps, merge rate x days to reset) x points per merged step",
    "a paid dollar costs the points of the credit's weekly budget: 100 / "
    "(ceiling x 7 / period days)",
    "merge rate = merged steps with a job dispatched in the window / days: "
    "the ledger records no merge time",
    "session and daily pools only cap use and carry no price",
]


def queue_steps_left(text):
    """The steps the plan README's Queue has not done, or None if it has no
    Queue section.

    An item not marked done counts the steps it names (a range counts each),
    and one that names none counts as one step of work.
    """
    if base.section(text, "Queue") is None:
        return None
    return sum(max(1, len(base.queue_steps(item["text"])))
               for item in base.parse_queue(text)["items"]
               if item["state"] != "done")


def exchange_rate(pools):
    """The points a dollar is worth, from the first credit pool with a period.

    The credit is russ's monthly budget for the paid API (the pool's
    `ceiling_usd` over its period). Dividing it to a week and setting that
    equal to a pool's 100 points says a dollar costs 100 / weekly dollars
    points. {"pp_per_usd", "pool", "weekly_usd"}, all None if no credit pool
    gives a period.
    """
    for pool in pools:
        if pool["kind"] != "credit" or not pool.get("ceiling_usd"):
            continue
        if not pool.get("window_start") or not pool.get("resets"):
            continue
        span = (base.parse_time(pool["resets"])
                - base.parse_time(pool["window_start"])) / DAY
        if span > 0:
            weekly = pool["ceiling_usd"] * POOL_WEEK_DAYS / span
            return {"pp_per_usd": POOL_POINTS / weekly,
                    "pool": pool["name"], "weekly_usd": weekly}
    return {"pp_per_usd": None, "pool": None, "weekly_usd": None}


def new_entry(pool, label, unit):
    return {
        "pool": pool["name"], "label": label, "kind": pool["kind"],
        "unit": unit, "price": None, "reason": None,
        "status": pool.get("status"), "remaining_pct": None,
        "days_to_reset": None, "steps_by_reset": None,
        "pct_per_merged_step": None, "demand_pct": None, "load": None}


def subscription_entry(pool, now, queue_steps, merge_rate, drawn):
    """One weekly or monthly pool's price; `reason` says why it has none (or
    is zero or full)."""
    label = pool["name"]
    out = new_entry(pool, label, UNIT_PP)
    if label not in quota_share.POOLS:
        out["reason"] = ("no weekly cost data: the ledger is converted per "
                         "weekly pool")
        return out
    if pool.get("used_pct") is None or not pool.get("resets"):
        out["reason"] = "no reading of the pool"
        return out
    days_left = (base.parse_time(pool["resets"]) - now) / DAY
    out["days_to_reset"] = max(0.0, days_left)
    out["remaining_pct"] = max(0.0, POOL_POINTS - pool["used_pct"])
    if days_left <= 0:
        out.update(price=0.0, reason="the window has reset; the reading is "
                   "of the window that ended")
        return out
    if out["remaining_pct"] == 0:
        out.update(price=REPLACEMENT_PRICE, reason="the pool is exhausted: "
                   "priced as its replacement")
        return out
    if queue_steps is None:
        out["reason"] = "the queue could not be read"
        return out
    per_step = 0.0 if label not in drawn else drawn[label]["per_merged_step"]
    out["pct_per_merged_step"] = per_step
    if per_step is None:
        out["reason"] = ("the points per merged step are unmeasured (a "
                         "merged step's job has no conversion)")
        return out
    out["steps_by_reset"] = min(queue_steps, merge_rate * days_left)
    out["demand_pct"] = out["steps_by_reset"] * per_step
    out["load"] = out["demand_pct"] / out["remaining_pct"]
    out["price"] = min(REPLACEMENT_PRICE, out["load"])
    return out


def paid_entries(pools, rate):
    """One entry per paid provider: the credit pools' and any other
    provider billed per token, which has no pool to read."""
    entries = []
    covered = set()
    why = None if rate["pp_per_usd"] else (
        "no credit pool with a period gives the exchange rate")
    for pool in pools:
        if pool["kind"] != "credit":
            continue
        covered.add(pool["provider"])
        out = new_entry(pool, quota_share.paid_label(pool["provider"]),
                        UNIT_USD)
        out.update(price=rate["pp_per_usd"], reason=why)
        spent = pool.get("used_usd")
        if pool.get("balance_usd") is not None:
            # A prepaid balance is what is left; it has no ceiling.
            out["remaining_usd"] = pool["balance_usd"]
        else:
            out["remaining_usd"] = (None if spent is None
                                    or pool.get("ceiling_usd") is None
                                    else pool["ceiling_usd"] - spent)
        entries.append(out)
    for provider in quota_share.PAID_PROVIDERS:
        if provider not in covered:
            out = new_entry({"name": quota_share.paid_label(provider),
                             "kind": "paid"},
                            quota_share.paid_label(provider), UNIT_USD)
            out.update(price=rate["pp_per_usd"], reason=why or (
                "billed per token and no pool is configured for it"))
            entries.append(out)
    return entries


def price(pools, now, queue_steps, merge_rate, drawn, notes=()):
    """The price of every pool at `now`.

    `pools` are state.json's pool rows, `queue_steps` the steps the queue has
    left (None if unknown), `merge_rate` the merged steps a day and `drawn`
    the points each pool gave per merged step (cost_model's
    per_merged_step["pools"]). Returns {"now", "unit", "exchange",
    "forecast", "pools", "notes"}.
    """
    rate = exchange_rate(pools)
    entries = [subscription_entry(pool, now, queue_steps, merge_rate, drawn)
               for pool in pools if pool["kind"] in PRICED_KINDS]
    return {
        "now": now.strftime("%Y-%m-%dT%H:%M:%SZ"),
        "unit": "pool-point (one percent of a weekly pool's allowance)",
        "exchange": rate,
        "forecast": {"queue_steps": queue_steps, "merge_rate": merge_rate},
        "pools": entries + paid_entries(pools, rate),
        "notes": list(notes) + NOTES}


def price_text(entry):
    if entry["price"] is None:
        return "unmeasured"
    if entry["unit"] == UNIT_USD:
        return "%.2f/$" % entry["price"]
    return "%.2f" % entry["price"]


def left_text(entry):
    if entry["unit"] == UNIT_USD:
        left = entry.get("remaining_usd")
        return "-" if left is None else "$%.2f" % left
    left = entry["remaining_pct"]
    return "-" if left is None else quota_share.number_text(left) + "%"


def demand_text(entry):
    if entry["demand_pct"] is None:
        return "-"
    return "%s (%.1f steps)" % (quota_share.number_text(entry["demand_pct"]),
                                entry["steps_by_reset"])


def render_text(result):
    """The table of prices, the exchange rate, the forecast and the notes."""
    rows = [("Pool", "Price", "Left", "Reset in", "Demand", "Status", "Why")]
    for e in result["pools"]:
        days = e["days_to_reset"]
        rows.append((e["label"], price_text(e), left_text(e),
                     "-" if days is None else "%.1f d" % days,
                     demand_text(e), e["status"] or "-", e["reason"] or "-"))
    widths = [max(len(r[i]) for r in rows) for i in range(len(rows[0]))]
    lines = ["  ".join(c.ljust(w) for c, w in zip(r, widths)).rstrip()
             for r in rows]
    rate = result["exchange"]
    lines += ["", "price in " + result["unit"]]
    if rate["pp_per_usd"] is None:
        lines.append("exchange rate: unmeasured (no credit pool has a "
                     "period)")
    else:
        lines.append("exchange rate: %.2f points per dollar (%s: $%.2f a "
                     "week is 100 points)" % (
                         rate["pp_per_usd"], rate["pool"], rate["weekly_usd"]))
    forecast = result["forecast"]
    steps = forecast["queue_steps"]
    lines.append("forecast: %s queue steps left, %.2f merged steps a day" % (
        "unknown" if steps is None else steps, forecast["merge_rate"]))
    return "\n".join(lines + [""] + ["- " + n for n in result["notes"]]) + "\n"
