# SPDX-License-Identifier: MIT
"""Funding a coordinator chain at its live seats (F941, Main 392-393).

Every level of the dispatch tree (Brooks over a sub-foreman over the
workers) pays its own measured tokens per dependent job. A level's points
per job are those tokens at the rate of the pool its seat is on now, read
from its live session state, so moving a seat re-homes and re-prices its
reservation at the next check. The jobs the chain can run are the fewest
any level's pool, the workers' own supply or the demand allows; each level
reserves that many jobs at its own cost, and a level whose own pool cannot
fund the workers' supply strands the rest, which is a breach.
formal/admission_chain_reference.tla is the reference this follows.
Unknown cost, rate, supply or quota is reported, never filled in.
"""

import json
import re

import admission_reservations as reservations
import tell

SUB_FOREMAN = re.compile(r"sub-foreman of ([A-Za-z][A-Za-z-]*)")


def dispatch_tree(text):
    """{lower-case name: lower-case parent or None} from the efforts roster:
    a row's `sub-foreman of NAME` names the foreman that dispatches to it."""
    tree = {}
    for line in text.splitlines():
        match = tell.ROW.match(line)
        if match:
            parent = SUB_FOREMAN.search(line)
            tree[match.group(1).lower()] = (parent.group(1).lower()
                                            if parent else None)
    return tree


def chain(owner, tree):
    """The coordinators from `owner` up to its root, nearest first."""
    found = [owner]
    while tree.get(found[-1]) is not None:
        parent = tree[found[-1]]
        if parent in found or parent not in tree:
            raise ValueError("no dispatch chain above " + found[-1])
        found.append(parent)
    return found


def seat(state, pools_of_model):
    """The pools a coordinator's turn draws on, from its live session state
    (model and backend), never from configuration; None if unreadable."""
    try:
        with open(state, encoding="utf-8") as stream:
            session = json.load(stream)
        model = session["model"]
        backend = session.get("backend")
        if not isinstance(model, str) or not model:
            return None
    except (OSError, ValueError, KeyError, TypeError):
        return None
    # Claude seats are priced on the Claude pools whatever the alias, as
    # admission_funding reads the stamped turns.
    pools = pools_of_model("claude" if backend == "claude" else model)
    return {"state": state, "model": model, "backend": backend,
            "pools": sorted(pools or [])}


def points_per_job(tokens, pools, rates):
    """{pool: points} a job costs a level whose seat draws on `pools`:
    its measured provider-neutral tokens per job at each pool's fitted
    points per cached read. None when either is unknown."""
    if not reservations.points(tokens):
        return None
    if tokens == 0:
        return {pool: 0.0 for pool in pools}
    if not pools or any(not reservations.points(rates.get(pool))
                        for pool in pools):
        return None
    return {pool: tokens * rates[pool] for pool in pools}


def _uncertain(levels, reason, owner=None):
    return {"reachable_jobs": None, "reservations": [], "breaches": [],
            "uncertain": [{"owner": owner, "reason": reason,
                           "chain": [row["owner"] for row in levels]}]}


def fund(levels, remaining, leaf_jobs, demand, leaf_costs=None):
    """Reservations per level and stranded-supply breaches for one chain.

    `levels`: [{"owner", "points_per_job": {pool: points} or None}];
    `remaining`: {pool: points left before the pool's reset};
    `leaf_jobs`: the jobs the workers' own (joint) supply reaches;
    `demand`: the dependent jobs queued; `leaf_costs`: {pool: points} a
    worker job draws on a pool that also holds a coordinator seat.
    """
    leaf_costs = leaf_costs or {}
    for row in levels:
        if row["points_per_job"] is None:
            return _uncertain(levels, "unmeasured cost per job", row["owner"])
    if not isinstance(leaf_jobs, int) or isinstance(leaf_jobs, bool):
        return _uncertain(levels, "unknown dependent supply")
    need = {}
    for row in levels:
        for pool, points in row["points_per_job"].items():
            if points > 0:
                need[pool] = need.get(pool, 0) + points
    for pool in need:
        need[pool] += leaf_costs.get(pool, 0)
        if not reservations.points(remaining.get(pool)):
            return _uncertain(levels, "no quota reading for " + pool)
    leaf_only = min(demand, leaf_jobs)
    reachable = min([leaf_only] + [int(remaining[pool] // points)
                                   for pool, points in need.items()])
    reachable = max(reachable, 0)
    chain_owners = [row["owner"] for row in levels]
    body = {"reachable_jobs": reachable, "leaf_jobs": leaf_only,
            "reservations": [], "breaches": [], "uncertain": []}
    for row in levels:
        for pool, points in sorted(row["points_per_job"].items()):
            if points > 0 and reachable > 0:
                body["reservations"].append({
                    "owner": row["owner"], "pool": pool,
                    "points": reachable * points, "jobs": reachable,
                    "points_per_job": points, "chain": chain_owners})
            if (points > 0 and leaf_only > reachable
                    and (reachable + 1) * need[pool] > remaining[pool]):
                body["breaches"].append({
                    "kind": "stranded quota", "owner": row["owner"],
                    "pool": pool, "stranded_jobs": leaf_only - reachable,
                    "reachable_jobs": reachable, "leaf_jobs": leaf_only,
                    "chain": chain_owners})
    return body
