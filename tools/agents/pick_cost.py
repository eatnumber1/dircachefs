# SPDX-License-Identifier: MIT
"""The choice of a model from a role's available chain entries by each
entry's loss (F965, Main 431-433).

Each entry costs `price x per_merge` pool points a merged step: the price of
the pool it draws (pool_price.py) times what the role and model have drawn
from it for each merged step (cost_data.py). Its loss is that cost, or zero
where the pool is free (price 0) or has a surplus, points its demand before
the reset leaves unspent (cost_data's `surplus`): using them displaces no
other work. A role whose chain declares tiers adds `tier_penalty` for each
tier an entry is below the best tier available. The entries are ranked by:

1. whether admission would refuse the entry now (a full pool, a busy slot,
   a stale meter): a refused entry ranks last, so no job queues behind a
   busy slot while another entry can start now;
2. whether the loss is known: an unmeasured one ranks after every known
   one, and never stops the comparison;
3. the loss plus the tier penalty;
4. TIE_BREAKS: the window that ends first (EDF), then the shortest measured
   service of a job, each unknown after known; a zero window ends now;
5. the better tier, KIND_ORDER, then the entry's name: a stable order. The
   chain order is no preference (Main 433: a model that meets the bar is
   considered equally to all others that met it).

The functions take plain values and read no file, so the model chain's
`pick` and the dashboard's plan choose alike. See README.md in this
directory, "Cost-based pick", for the formula and its reasoning.
"""

import collections
import math

# `facts` is what the dashboard's plan caches for one entry of one role
# (cost_data.entry_facts), or None where it has none; `tier` is the entry's
# tier, None where the chain declares none; `admission` is admission's view
# of the entry now (admission.pick_view: "refused", "window_end", "service"),
# None where it was not asked.
Candidate = collections.namedtuple(
    "Candidate", ["entry", "tier", "facts", "admission"], defaults=(None,))
Choice = collections.namedtuple("Choice", ["entry", "why", "rows"])

PRICE_PER_USD = "pp per usd"
NO_DATA = "no cost data for this entry"
NO_FIGURE = "no usable figure"
# The order of the tie-breaks after the loss: Main 432 keeps them separate so
# that russ may swap them.
TIE_BREAKS = ("window_end", "service")
# The window_end of a zero window (a free or local pool): it ends no later
# than every other window, at the end of the pick's own tick
# (formal/admission_pick_loss.tla:PoolEnd: now + 1), whatever the host's
# clock; a tie with a paced window ending then goes to the zero window, one
# of the pools Earliest allows.
ENDS_NOW = "now"
TIE_TEXT = {"window_end": "its window ends first",
            "service": "its jobs have the shortest measured service"}
# The stable order of a tie on everything else, after the better tier: local
# capacity (ours: no other user's limit shares it, Main 431 "Yubaba stays
# first"), then a free provider's, then the rest, then the name.
KIND_ORDER = {"local": 0, "free": 1}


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


def has_surplus(facts, price):
    """Whether the plan says the pool has a surplus that would expire
    unspent and that is why its loss is zero: not on a free pool, whose loss
    is zero anyway, and never for a paid dollar."""
    return (price != 0 and facts.get("surplus") is True
            and facts.get("price_unit") != PRICE_PER_USD)


def loss_of(facts, price, cost):
    """The points an entry's job takes from other work: none where the pool
    is free or has a surplus that would expire unspent, else its cost
    (None when that is unmeasured)."""
    if price == 0 or has_surplus(facts, price):
        return 0.0
    return cost


def row_of(candidate, step_penalty, best_tier):
    """One candidate's figures: {"entry", "tier", "pool", "price",
    "price_unit", "price_why", "per_merge", "per_merge_unit",
    "per_merge_why", "cost", "loss", "surplus", "penalty", "kind",
    "total", "refused", "window_end", "service", "note"}.

    A figure that is None is unmeasured, and `*_why` says why; `penalty` is
    None where the chain declares no tiers, and `total` (the loss plus the
    penalty) where the loss or the penalty is. `refused`, `window_end` and
    `service` are admission's view, None where it says nothing; a zero
    window's end is ENDS_NOW (admission.pick_view), and so is the end of
    a local or free entry that neither admission nor the plan gives one.
    """
    facts = candidate.facts or {}
    view = candidate.admission or {}
    price = number(facts.get("price"))
    per_merge = number(facts.get("per_merge"))
    cost = None if price is None or per_merge is None else price * per_merge
    loss = loss_of(facts, price, cost)
    penalty = None
    if step_penalty is not None and candidate.tier is not None:
        penalty = step_penalty * (candidate.tier - best_tier)
    price_why = reason(candidate.facts, price, "price_why")
    per_merge_why = reason(candidate.facts, per_merge, "per_merge_why")
    # Admission's reading of the window is newer than the plan's.
    end = view.get("window_end") or facts.get("window_end")
    # formal/admission_pick_loss.tla:PoolEnd: a local or free entry the
    # cost data leaves unpooled and no view gives an end has no window, so
    # its capacity ends now, not at an unknown reset after every paced
    # pool. One with an end, such as a free tier's daily pool, keeps it. A
    # zero price alone does not imply either (a priced pool can have
    # surplus).
    if (end is None and facts.get("pool") in (None, "unpooled")
            and facts.get("kind") in KIND_ORDER):
        end = ENDS_NOW
    return {
        "entry": candidate.entry, "tier": candidate.tier,
        "pool": facts.get("pool"), "price": price,
        "price_unit": facts.get("price_unit"), "price_why": price_why,
        "per_merge": per_merge, "per_merge_unit": facts.get("per_merge_unit"),
        "per_merge_why": per_merge_why, "cost": cost, "loss": loss,
        "surplus": has_surplus(facts, price), "penalty": penalty,
        "kind": facts.get("kind"),
        "total": None if loss is None or penalty is None else loss + penalty,
        "refused": view.get("refused") or None,
        "window_end": end if isinstance(end, str) and end else None,
        "service": number(view.get("service")),
        "note": "; ".join(w for w in (price_why, per_merge_why) if w) or None}


def _tie_value(row, key):
    """A tie-break's sort value: ENDS_NOW sorts before any ISO time."""
    if row[key] == ENDS_NOW:
        return ""
    return row[key] or 0


def rank(row):
    """The sort key of a row: refused last, an unknown loss after a known
    one, the total (the penalty alone where the loss is unknown), the
    TIE_BREAKS each unknown after known, then the better tier (a lower tier
    that ties has paid its penalty and gained nothing), then the name. ISO
    times in one zone sort as text, and ENDS_NOW before them all."""
    value = row["total"]
    if value is None:
        value = row["penalty"] or 0.0
    ties = tuple((row[key] is None, _tie_value(row, key))
                 for key in TIE_BREAKS)
    return (row["refused"] is not None, row["loss"] is None, value) + ties + (
        row["tier"] or 0, KIND_ORDER.get(row["kind"], len(KIND_ORDER)),
        row["entry"])


def decider(winner, other):
    """What put `winner` ahead of `other`, ranked next to it, when their
    totals tie; None when the totals decided. Both are admitted with a
    known total (why_text asks only then)."""
    if winner["total"] != other["total"]:
        return None
    for key in TIE_BREAKS:
        if winner[key] != other[key]:
            return TIE_TEXT[key]
    if winner["tier"] != other["tier"]:
        return "the better tier"
    if winner["kind"] != other["kind"] and winner["kind"] in KIND_ORDER:
        return "%s capacity first" % winner["kind"]
    return "by name, the chain order being no preference"


def why_text(rows, ranked, tiered):
    """Why ranked[0] won: what it beat, by what, and what ranked last."""
    winner = ranked[0]
    if not tiered:
        return "chain order: the role declares no tiers"
    if len(rows) == 1:
        return "the only entry available"
    # Only what ranked below the winner is said to rank after it.
    unknown = sum(1 for r in ranked[1:] if r["loss"] is None
                  and r["refused"] is None)
    refused = sum(1 for r in rows if r["refused"] is not None)
    tail = ""
    if unknown:
        tail += "; %d unmeasured, ranked after" % unknown
    if refused:
        tail += "; %d refused by admission now, ranked last" % refused
    if winner["refused"] is not None:
        return ("admission refuses every entry now; %s ranks first of them "
                "(%s)" % (winner["entry"], winner["refused"]))
    if winner["loss"] is None:
        # A refused entry, ranked last, may have a measured loss.
        return ("no entry that can start now has a measured loss; %s ranks "
                "first by its tier, "
                "then %s%s" % (winner["entry"], ", then ".join(
                    TIE_TEXT[k] for k in TIE_BREAKS) + ", then its name",
                    tail))
    other = ranked[1]
    text = "lowest total %.2f (loss %.2f + penalty %.2f)" % (
        winner["total"], winner["loss"], winner["penalty"])
    if other["total"] is not None and other["refused"] is None:
        text += ", below %s at %.2f" % (other["entry"], other["total"])
        tie = decider(winner, other)
        if tie:
            text += " (a tie: %s)" % tie
    return text + tail


def choose(candidates, step_penalty):
    """The Choice among `candidates`, the available entries.

    `step_penalty` is the points a merged step costs for each tier below the
    best available, None for a chain with no tiers, which is decided by its
    order alone (its first entry). A chain with tiers is ranked by `rank`:
    a choice is still made when nothing is measured or admission refuses
    every entry, and the rows keep the candidates' order.
    """
    if not candidates:
        return Choice(None, "no entry is available", [])
    tiered = (step_penalty is not None
              and all(c.tier is not None for c in candidates))
    best = min(c.tier for c in candidates) if tiered else None
    rows = [row_of(c, step_penalty if tiered else None, best)
            for c in candidates]
    ranked = sorted(rows, key=rank) if tiered else rows
    return Choice(ranked[0]["entry"], why_text(rows, ranked, tiered), rows)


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
    if all(r["refused"] is not None for r in top):
        return ("stepped down from tier %d to tier %d (%s): admission "
                "refuses every tier %d entry now (%s: %s)" % (
                    best, won["tier"], won["entry"], best, top[0]["entry"],
                    top[0]["refused"]))
    other = min(top, key=rank)
    return ("stepped down from tier %d (%s, total %s) to tier %d (%s, total "
            "%s): the loss saved is more than the penalty" % (
                best, other["entry"],
                "unmeasured" if other["total"] is None
                else "%.2f" % other["total"], won["tier"], won["entry"],
                "unmeasured" if won["total"] is None
                else "%.2f" % won["total"]))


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


def loss_text(row):
    if row["loss"] is None:
        return "unmeasured"
    return "%.2f%s" % (row["loss"], " (surplus)" if row.get("surplus") else "")


def total_text(row):
    if row["penalty"] is None:
        return "-"
    return "unmeasured" if row["total"] is None else "%.2f" % row["total"]


def row_text(row):
    """One line: ENTRY: tier T, POOL, price P, per merge M, cost C, loss L,
    penalty N, total X, then admission's window end, service and refusal
    where it says them. A row cached before the loss (F965) has none."""
    text = "%s: tier %s, %s, price %s, per merge %s, cost %s" % (
        row["entry"], "-" if row["tier"] is None else row["tier"],
        row["pool"] or "-", price_text(row), per_merge_text(row),
        "unmeasured" if row["cost"] is None else "%.2f" % row["cost"])
    if "loss" in row:
        text += ", loss %s" % loss_text(row)
    text += ", penalty %s, total %s" % (
        "-" if row["penalty"] is None else "%.2f" % row["penalty"],
        total_text(row))
    if row.get("window_end"):
        text += ", window ends %s" % row["window_end"]
    if row.get("service") is not None:
        text += ", service %.0f s" % row["service"]
    if row.get("refused"):
        text += ", refused by admission (%s)" % row["refused"]
    return text
