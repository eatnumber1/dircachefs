# SPDX-License-Identifier: MIT
"""The choice of a model from a role's available chain entries by expected
cost.

Each entry costs `price x per_merge` pool points a merged step: the price of
the pool it draws (pool_price.py) times what the role and model have drawn
from it for each merged step (cost_data.py). A role whose chain declares tiers
adds `tier_penalty` for each tier an entry is below the best tier available.
The functions take plain values and read no file, so the model chain's `pick`
and the dashboard's plan choose alike. See README.md in this directory,
"Cost-based pick", for the formula and its reasoning.
"""

import collections
import math

# `facts` is what the dashboard's plan caches for one entry of one role
# (cost_data.entry_facts), or None where it has none; `tier` is the entry's
# tier, None where the chain declares none.
Candidate = collections.namedtuple("Candidate", ["entry", "tier", "facts"])
Choice = collections.namedtuple("Choice", ["entry", "why", "rows"])

PRICE_PER_USD = "pp per usd"
NO_DATA = "no cost data for this entry"
NO_FIGURE = "no usable figure"


def number(value):
    """`value` as a float if it is a finite number, else None (a boolean is
    not a number; a damaged cache must not pass for a price)."""
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        return None
    return float(value) if math.isfinite(value) else None


def reason(facts, figure, key):
    """Why `figure` is unmeasured: the facts' own `key`, else a default."""
    if figure is not None:
        return None
    if not facts:
        return NO_DATA
    return facts.get(key) or NO_FIGURE


def row_of(candidate, step_penalty, best_tier):
    """One candidate's figures: {"entry", "tier", "pool", "price",
    "price_unit", "price_why", "per_merge", "per_merge_unit",
    "per_merge_why", "cost", "penalty", "total", "note"}.

    A figure that is None is unmeasured, and `*_why` says why; `penalty` is
    None where the chain declares no tiers, and `total` where the cost or the
    penalty is.
    """
    facts = candidate.facts or {}
    price = number(facts.get("price"))
    per_merge = number(facts.get("per_merge"))
    cost = None if price is None or per_merge is None else price * per_merge
    penalty = None
    if step_penalty is not None and candidate.tier is not None:
        penalty = step_penalty * (candidate.tier - best_tier)
    price_why = reason(candidate.facts, price, "price_why")
    per_merge_why = reason(candidate.facts, per_merge, "per_merge_why")
    return {
        "entry": candidate.entry, "tier": candidate.tier,
        "pool": facts.get("pool"), "price": price,
        "price_unit": facts.get("price_unit"), "price_why": price_why,
        "per_merge": per_merge, "per_merge_unit": facts.get("per_merge_unit"),
        "per_merge_why": per_merge_why, "cost": cost, "penalty": penalty,
        "total": None if cost is None or penalty is None else cost + penalty,
        "note": "; ".join(w for w in (price_why, per_merge_why) if w) or None}


def why_text(rows, winner, tiered):
    if not tiered:
        return "chain order: the role declares no tiers"
    if len(rows) == 1:
        return "the only entry available"
    measured = [r for r in rows if r["total"] is not None]
    left = len(rows) - len(measured)
    kept = "; %d unmeasured, left in chain order" % left if left else ""
    if winner["total"] is None:
        return ("chain order: %s is unmeasured (%s), so no later entry is "
                "compared with it" % (winner["entry"], winner["note"]))
    if len(measured) < 2:
        return ("chain order: fewer than two entries can be compared (%d "
                "unmeasured)" % left)
    if winner is rows[0]:
        return ("first in the chain, total %.2f, and no later entry totals "
                "less%s" % (winner["total"], kept))
    return ("lowest total %.2f (cost %.2f + penalty %.2f), below %s at %.2f%s"
            % (winner["total"], winner["cost"], winner["penalty"],
               rows[0]["entry"], rows[0]["total"], kept))


def choose(candidates, step_penalty):
    """The Choice among `candidates`, the available entries in chain order.

    `step_penalty` is the points a merged step costs for each tier below the
    best available, None for a chain with no tiers, which is decided by its
    order alone. The first entry is the default. A later entry replaces the
    leader only if both have a total and its total is less, so a tie stays with
    the entry earlier in the chain and an entry with no figure is neither
    displaced by a later one nor displaces an earlier one: chain order stands
    for it, and a choice is still made when nothing is measured.
    """
    if not candidates:
        return Choice(None, "no entry is available", [])
    tiered = (step_penalty is not None
              and all(c.tier is not None for c in candidates))
    best = min(c.tier for c in candidates) if tiered else None
    rows = [row_of(c, step_penalty if tiered else None, best)
            for c in candidates]
    winner = rows[0]
    for row in rows[1:]:
        if (tiered and row["total"] is not None
                and winner["total"] is not None
                and row["total"] < winner["total"]):
            winner = row
    return Choice(winner["entry"], why_text(rows, winner, tiered), rows)


def stepped_down(choice):
    """A sentence saying so if the choice is of a lower tier than the best
    available, else None: the standing rule is that a pick never goes down a
    tier silently (docs/plan/orchestrator.md, "Model chains")."""
    tiers = [r["tier"] for r in choice.rows if r["tier"] is not None]
    won = next((r for r in choice.rows if r["entry"] == choice.entry), None)
    if won is None or won["tier"] is None or won["tier"] == min(tiers):
        return None
    best = min(tiers)
    top = [r for r in choice.rows if r["tier"] == best]
    measured = [r for r in top if r["total"] is not None]
    other = min(measured, key=lambda r: r["total"]) if measured else top[0]
    return ("stepped down from tier %d (%s, total %s) to tier %d (%s, total "
            "%.2f): the cost saved is more than the penalty" % (
                best, other["entry"],
                "unmeasured" if other["total"] is None
                else "%.2f" % other["total"], won["tier"], won["entry"],
                won["total"]))


def price_text(row):
    if row["price"] is None:
        return "unmeasured (%s)" % row["price_why"]
    if row["price_unit"] == PRICE_PER_USD:
        return "%.2f pp/usd" % row["price"]
    return "%.2f" % row["price"]


def per_merge_text(row):
    if row["per_merge"] is None:
        return "unmeasured (%s)" % row["per_merge_why"]
    return "%.2f %s" % (row["per_merge"], row["per_merge_unit"] or "pp")


def total_text(row):
    if row["penalty"] is None:
        return "-"
    return "unmeasured" if row["total"] is None else "%.2f" % row["total"]


def row_text(row):
    """One line: ENTRY: tier T, POOL, price P, per merge M, cost C, penalty
    N, total X."""
    return ("%s: tier %s, %s, price %s, per merge %s, cost %s, penalty %s, "
            "total %s" % (
                row["entry"], "-" if row["tier"] is None else row["tier"],
                row["pool"] or "-", price_text(row), per_merge_text(row),
                "unmeasured" if row["cost"] is None else "%.2f" % row["cost"],
                "-" if row["penalty"] is None else "%.2f" % row["penalty"],
                total_text(row)))
