# SPDX-License-Identifier: MIT
"""Dependency supply inputs for F941 (Main 385-390).

Models in roles' chains are alternatives. Pools drawn by one model are not:
all are charged on their own clocks. No measurements or future periods are
invented here, and no coordinator funding is inferred from a class share.
"""

import datetime
import math

import admission_reservations as reservations


def worker_routes(chains, roles, pools_of_model):
    """One profile per model, retaining every role that can dispatch it."""
    result = {}
    for name in sorted(set(roles)):
        role = chains.roles.get(name)
        if role is None:
            raise ValueError("unknown worker role: " + name)
        for model in role.models + role.non_deciding:
            pools = sorted({pool["name"] for pool in pools_of_model(model)})
            row = result.setdefault(
                model, {"model": model, "roles": [], "pools": pools})
            if name not in row["roles"]:
                row["roles"].append(name)
    return [result[model] for model in sorted(result)]


def unknown(reason):
    return {"units": None, "schedule": [], "reason": reason}


def joint_supply(pools, history, costs, now, ending, service_seconds, *,
                 stale_after, held=None):
    """Maximal launch supply for a homogeneous route of k slots or none.

    Costs and service are cited profile inputs supplied by the caller. Known
    per-pool periods replenish independently; zero windows retain no charge.
    Each output batch is a serial witness, compressed rather than allocating
    one record per prospective worker unit. The launch-charge abstraction is
    the reference's, not a streaming-cost guarantee. Unsupported/missing
    envelopes are uncertainty, never fictitious zero or infinite supply.
    """
    if not pools:
        return unknown("model draws no known pools")
    if ending <= now:
        return {"units": 0, "schedule": []}
    held = held or {}
    resources = []
    missing = []
    blocked = False
    for pool in pools:
        resource, why, blocks = _resource(pool, costs.get(pool["name"]),
                                          history, now, ending, stale_after,
                                          held.get(pool["name"], 0))
        blocked = blocked or blocks
        if why:
            missing.append(why)
        elif resource:
            resources.append(resource)
    # A known co-drawn blocker proves unreachability even if another meter
    # or service envelope is unknown. It must not donate a claim or reserve.
    if blocked:
        return {"units": 0, "schedule": []}
    if missing:
        return unknown("; ".join(missing))
    limits = [pool["concurrency"] for pool in pools
              if "concurrency" in pool]
    if any(not reservations.points(limit) or limit <= 0 for limit in limits):
        return unknown("invalid worker concurrency envelope")
    # Main 397: a k-slot route starts k jobs per service interval; a metered
    # route (no slot limit) starts every job its joint quota reaches, and so
    # needs no duration. formal/admission_dependency_reference.tla:
    # ClosedFormSupply is the same count.
    slots = min(limits) if limits else None
    if slots is not None and (not reservations.points(service_seconds)
                              or service_seconds <= 0):
        return unknown("missing positive worker service envelope")
    if slots is None and not any(item["cost"] > 0 for item in resources):
        return unknown("unbounded supply: no slot limit and no retained quota")
    return _schedule(resources, slots, service_seconds, now, ending)


def _resource(pool, cost, history, now, ending, stale_after, held):
    """One pool of a route as (resource, missing reason, blocks): the
    resource is None for a zero-window pool, which retains no budget, or
    when the reason names what is missing; blocks is True when the pool
    alone cannot pay one launch before `ending`."""
    name = pool["name"]
    if not reservations.points(cost):
        return None, "missing unit cost for " + name, False
    if pool.get("window_seconds") == 0:
        # Instantaneous local service has no retained budget; its slot
        # and measured service envelope bound its supply before ending.
        target = pool.get("target")
        if target is not None and reservations.points(target):
            return None, None, cost > target
        if cost > 0 or target is not None:
            return None, "missing instantaneous ceiling for " + name, False
        return None, None, False
    rows = [row for row in history if row.get("pool") == name
            and reservations.instant(row["when"]) <= now]
    row = max(rows, key=lambda item: reservations.instant(item["when"]),
              default=None)
    if (row is None or not row.get("resets")
            or now - reservations.instant(row["when"]) > stale_after
            or not reservations.points(row.get("used_pct"))):
        return None, "missing fresh meter for " + name, False
    reset = reservations.instant(row["resets"])
    target = pool.get("target")
    if (reset <= now or not reservations.points(target)
            or not reservations.points(held)):
        return None, "invalid current quota envelope for " + name, False
    # A reserve or a ramp moves the ceiling with the time to the reset
    # (admission.pool_target), so the fixed target is not the supply.
    if pool.get("reserve", 0) or pool.get("ramp_hours", 0):
        why = "dynamic ceiling needs a supply envelope for " + name
        return None, why, False
    available = max(0, target - row["used_pct"] - held)
    period = pool.get("window_seconds")
    if period is None and reservations.points(pool.get("period_hours")):
        period = pool["period_hours"] * 3600
    return ({"name": name, "cost": cost, "target": target,
             "available": available, "reset": reset, "period": period},
            None, cost > available and reset >= ending)


def _replenish(resource, at, ending):
    """Refills `resource` if its window reset by `at` and moves its reset to
    the next one; False when its period is unknown."""
    if resource["reset"] > at:
        return True
    period = resource["period"]
    if not reservations.points(period) or period <= 0:
        return False
    count = math.floor((at - resource["reset"]).total_seconds() / period) + 1
    # Never construct an out-of-range datetime just to express a reset
    # beyond the planning horizon.
    seconds = count * period
    if seconds >= (ending - resource["reset"]).total_seconds():
        resource["reset"] = ending
    else:
        resource["reset"] += datetime.timedelta(seconds=seconds)
    resource["available"] = resource["target"]
    return True


def _schedule(resources, slots, service_seconds, now, ending):
    """The launches `resources` pay for from `now` until `ending`, in
    batches of at most `slots` per service interval (all at once when
    slots is None), each waiting for every pool to afford it."""
    at = now
    total = 0
    schedule = []
    while at < ending:
        for resource in resources:
            if not _replenish(resource, at, ending):
                return unknown("missing replenishment period for " +
                               resource["name"])
        blockers = [resource for resource in resources
                    if resource["cost"] > resource["available"]]
        if blockers:
            at = max(resource["reset"] for resource in blockers)
            continue
        boundary = min([ending] + [item["reset"] for item in resources])
        capacity = math.inf
        if slots is not None:
            starts = (boundary - at).total_seconds() / service_seconds
            if not math.isfinite(starts):
                return unknown("unrepresentable service arithmetic")
            capacity = slots * math.ceil(starts)
        for resource in resources:
            if resource["cost"] > 0:
                units = resource["available"] / resource["cost"]
                if not math.isfinite(units):
                    return unknown("unrepresentable unit-cost arithmetic")
                capacity = min(capacity, math.floor(units))
        if capacity <= 0 or not math.isfinite(capacity):
            return unknown("unrepresentable service or quota arithmetic")
        # Unit i of a batch starts at starts_at + (i // slots) * spacing.
        width = slots if slots is not None else capacity
        spacing = service_seconds if slots is not None else 0
        schedule.append({"starts_at": at.isoformat(), "units": capacity,
                         "slots": width, "spacing_seconds": spacing})
        total += capacity
        for resource in resources:
            resource["available"] -= capacity * resource["cost"]
        if slots is None:
            # Every reachable start is now; the next is at a reset.
            at = boundary
            continue
        advance = math.ceil(capacity / slots) * service_seconds
        if advance >= (ending - at).total_seconds():
            at = ending
        else:
            at += datetime.timedelta(seconds=advance)
    return {"units": total, "schedule": schedule}
