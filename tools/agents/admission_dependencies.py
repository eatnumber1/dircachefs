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
            row = result.setdefault(model, {"model": model, "roles": [],
                "pools": sorted({pool["name"] for pool in pools_of_model(model)})})
            if name not in row["roles"]:
                row["roles"].append(name)
    return [result[model] for model in sorted(result)]


def unknown(reason):
    return {"units": None, "schedule": [], "reason": reason}


def joint_supply(pools, history, costs, now, ending, service_seconds, *,
                 stale_after, held=None):
    """Maximal launch supply for a homogeneous, physically single-slot route.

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
        name = pool["name"]
        cost = costs.get(name)
        if not reservations.points(cost):
            missing.append("missing unit cost for " + name)
            continue
        if pool.get("window_seconds") == 0:
            # Instantaneous local service has no retained budget; its slot
            # and measured service envelope bound its supply before ending.
            target = pool.get("target")
            if target is not None and reservations.points(target):
                if cost > target:
                    blocked = True
            elif cost > 0 or target is not None:
                missing.append("missing instantaneous ceiling for " + name)
            continue
        rows = [row for row in history if row.get("pool") == name
                and reservations.instant(row["when"]) <= now]
        row = max(rows, key=lambda item: reservations.instant(item["when"]),
                  default=None)
        if (row is None or not row.get("resets")
                or now - reservations.instant(row["when"]) > stale_after
                or not reservations.points(row.get("used_pct"))):
            missing.append("missing fresh meter for " + name)
            continue
        reset = reservations.instant(row["resets"])
        target = pool.get("target")
        if (reset <= now or not reservations.points(target)
                or not reservations.points(held.get(name, 0))):
            missing.append("invalid current quota envelope for " + name)
            continue
        if pool.get("reserve", 0):
            missing.append("dynamic reserve needs a supply envelope for " + name)
            continue
        available = max(0, target - row["used_pct"] - held.get(name, 0))
        if cost > available and reset >= ending:
            blocked = True
        period = pool.get("window_seconds")
        if period is None and reservations.points(pool.get("period_hours")):
            period = pool["period_hours"] * 3600
        resources.append({"name": name, "cost": cost, "target": target,
                          "available": available, "reset": reset,
                          "period": period})
    # A known co-drawn blocker proves unreachability even if another meter
    # or service envelope is unknown. It must not donate a claim or reserve.
    if blocked:
        return {"units": 0, "schedule": []}
    if missing:
        return unknown("; ".join(missing))
    if not reservations.points(service_seconds) or service_seconds <= 0:
        return unknown("missing positive worker service envelope")
    limits = [pool["concurrency"] for pool in pools
              if "concurrency" in pool]
    if any(not reservations.points(limit) or limit <= 0 for limit in limits):
        return unknown("invalid worker concurrency envelope")
    if not limits or min(limits) != 1:
        return unknown("joint supply currently requires a single-slot envelope")
    at = now
    total = 0
    schedule = []
    while at < ending:
        for resource in resources:
            if resource["reset"] <= at:
                period = resource["period"]
                if not reservations.points(period) or period <= 0:
                    return unknown("missing replenishment period for " +
                                   resource["name"])
                count = math.floor((at - resource["reset"]).total_seconds()
                                   / period) + 1
                # Never construct an out-of-range datetime just to express
                # a reset beyond the planning horizon.
                seconds = count * period
                if seconds >= (ending - resource["reset"]).total_seconds():
                    resource["reset"] = ending
                else:
                    resource["reset"] += datetime.timedelta(seconds=seconds)
                resource["available"] = resource["target"]
        blockers = [resource for resource in resources
                    if resource["cost"] > resource["available"]]
        if blockers:
            at = max(resource["reset"] for resource in blockers)
            continue
        boundary = min([ending] + [item["reset"] for item in resources])
        seconds = (boundary - at).total_seconds()
        starts = seconds / service_seconds
        if not math.isfinite(starts):
            return unknown("unrepresentable service arithmetic")
        capacity = math.ceil(starts)
        for resource in resources:
            if resource["cost"] > 0:
                units = resource["available"] / resource["cost"]
                if not math.isfinite(units):
                    return unknown("unrepresentable unit-cost arithmetic")
                capacity = min(capacity, math.floor(units))
        if capacity <= 0:
            return unknown("unrepresentable service or quota arithmetic")
        schedule.append({"starts_at": at.isoformat(), "units": capacity,
                         "spacing_seconds": service_seconds})
        total += capacity
        for resource in resources:
            resource["available"] -= capacity * resource["cost"]
        advance = capacity * service_seconds
        if advance >= (ending - at).total_seconds():
            at = ending
        else:
            at += datetime.timedelta(seconds=advance)
    return {"units": total, "schedule": schedule}
