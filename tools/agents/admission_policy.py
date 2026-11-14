# SPDX-License-Identifier: MIT
"""Online surplus admission and checked preferred-work witnesses (P1/P2).

Only currently supplied commitments participate; this is not the reference
oracle's access to future arrivals. Missing cost/service/route evidence is
not proof that another job will spend quota before expiry. Class rank is a
temporary fallback; explicit work claims carry priority and expiry backward.
"""

import datetime
import json

import admission_reservations as reservations


def claims(value):
    """Transportable work claims; message text is never parsed for these."""
    if not isinstance(value, list):
        return []
    result = []
    for item in value:
        if (not isinstance(item, dict) or not isinstance(item.get("owner"), str)
                or not item["owner"] or not reservations.points(
                    item.get("priority")) or item["priority"] <= 0):
            continue
        claim = {"owner": item["owner"], "priority": item["priority"]}
        try:
            if item.get("expires_at") is not None:
                reservations.instant(item["expires_at"])
                claim["expires_at"] = item["expires_at"]
        except (ValueError, TypeError, AttributeError):
            continue
        for field in ("points", "remaining_service_seconds"):
            if item.get(field) is not None:
                if not reservations.points(item[field]):
                    break
                claim[field] = item[field]
        else:
            if isinstance(item.get("pool"), str):
                claim["pool"] = item["pool"]
            result.append(claim)
    return result


def read_claims(text):
    try:
        return claims(json.loads(text))
    except (TypeError, ValueError):
        return []


def inherited(job, now):
    rank = job.get("work_priority")
    explicit = reservations.points(rank) and rank > 0
    if rank is None:
        rank = job.get("class") or job.get("priority", 3)
    if not reservations.points(rank) or rank <= 0:
        rank = 3
    expiry = None
    if job.get("expires_at"):
        try:
            expiry = reservations.instant(job["expires_at"])
        except (ValueError, TypeError, AttributeError):
            pass
    live = []
    for claim in claims(job.get("work_claims", [])):
        end = (reservations.instant(claim["expires_at"])
               if "expires_at" in claim else None)
        if end is not None and end <= now:
            continue
        remaining = claim.get("remaining_service_seconds", 0)
        if end is not None and remaining > (end - now).total_seconds():
            continue
        if not explicit and not live:
            rank = claim["priority"]
        live.append(claim)
        rank = min(rank, claim["priority"])
        if end is not None:
            end -= datetime.timedelta(
                seconds=remaining)
            expiry = end if expiry is None else min(expiry, end)
    return rank, expiry, live


def candidate(other, pool, now, window_end, mine):
    """A ready, pinned, committed job with a bounded before-expiry spend."""
    name = pool["name"]
    if (other.get("pool") != name or other.get("ready") is not True
            or other.get("committed") is not True
            or not isinstance(other.get("id"), str) or not other["id"]
            or other["id"] == mine.get("id")
            or other.get("depends")
            or other.get("eligible_pools", [name]) != [name]):
        return None
    cost = other.get("cost_bound_points")
    duration = other.get("service_seconds")
    if (not reservations.points(cost) or cost <= 0
            or not reservations.points(duration) or duration <= 0):
        return None
    rank, expiry, inherited_claims = inherited(other, now)
    if not reservations.points(rank) or rank <= 0:
        return None
    expiry = min(expiry, window_end) if expiry is not None else window_end
    if duration > (expiry - now).total_seconds():
        return None
    return {"id": other["id"], "priority": rank, "points": cost,
            "service_seconds": duration, "expires_at": expiry.astimezone(
                datetime.timezone.utc).isoformat(),
            "work_claims": inherited_claims}


def schedule(jobs, now):
    """A serial schedule is a sufficient joint witness on one free slot."""
    at = now
    result = []
    for job in sorted(jobs, key=lambda item: (item["expires_at"], item["id"])):
        if job["service_seconds"] > (
                reservations.instant(job["expires_at"]) - at).total_seconds():
            return None
        end = at + datetime.timedelta(seconds=job["service_seconds"])
        if end > reservations.instant(job["expires_at"]):
            return None
        result.append(dict(job, starts_at=at.isoformat(), ends_at=end.isoformat()))
        at = end
    return result


def scarcity_refusal(pool, history, job, queued, now, ceiling):
    if pool.get("window_seconds") == 0:
        return None
    rows = [row for row in history if row.get("pool") == pool["name"]
            and reservations.instant(row["when"]) <= now]
    if not rows:
        return None
    latest = max(rows, key=lambda row: reservations.instant(row["when"]))
    if not latest.get("resets"):
        return None
    window_end = reservations.instant(latest["resets"])
    if window_end <= now:
        return None
    remaining = (ceiling - latest["used_pct"]
                 - job.get("reserved_points", {}).get(pool["name"], 0))
    cost = job.get("cost_bounds", {}).get(pool["name"],
                                         job.get("cost_bound_points"))
    # Unknown cost is reported by the accounting caller, not fabricated into
    # displacement evidence. The physical ceiling is checked separately.
    rank, expiry, _ = inherited(job, now)
    mine_expiry = min(expiry, window_end) if expiry else window_end
    options = []
    seen = {}
    for other in queued:
        if not isinstance(other, dict):
            continue
        item = candidate(other, pool, now, window_end, job)
        if item is not None and (
                item["priority"] < rank or (
                    item["priority"] == rank and reservations.instant(
                        item["expires_at"]) < mine_expiry)):
            seen.setdefault(item["id"], []).append(item)
    # Conflicting duplicate identities are not independent commitments.
    for versions in seen.values():
        if all(item == versions[0] for item in versions):
            options.append(versions[0])
    chosen = []
    for item in sorted(options, key=lambda item: (
            item["priority"], item["expires_at"], item["id"])):
        trial = chosen + [item]
        if sum(entry["points"] for entry in trial) <= remaining:
            if schedule(trial, now) is not None:
                chosen = trial
    committed = sum(entry["points"] for entry in chosen)
    if not chosen:
        return None
    quota_displaced = reservations.points(cost) and committed + cost > remaining
    service_displaced = False
    duration = job.get("service_seconds")
    if (pool.get("concurrency") == 1 and reservations.points(duration)
            and duration > 0):
        if duration > (window_end - now).total_seconds():
            service_displaced = True
        else:
            service_displaced = schedule(
                chosen, now + datetime.timedelta(seconds=duration)) is None
    if not quota_displaced and not service_displaced:
        return None
    return "preferred spend before expiry: " + json.dumps({
        "pool": pool["name"], "expires_at": window_end.isoformat(),
        "committed_points": committed, "available_points": remaining,
        "displaced_by": job.get("id"), "preferred": schedule(chosen, now),
        "displacement": "quota" if quota_displaced else "service",
    }, sort_keys=True)
