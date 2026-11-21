# SPDX-License-Identifier: MIT
"""Online surplus admission and checked preferred-work witnesses (P1/P2).

Only currently supplied commitments participate; this is not the reference
oracle's access to future arrivals. Missing cost/service/route evidence is
not proof that another job will spend quota before expiry. Class rank is a
temporary fallback; explicit work claims carry priority and expiry backward.
"""

import datetime
import json
import os
import re

import admission_reservations as reservations

# The extended attribute a queued message's work claims travel in
# (foreman_session.queue writes it; message text is never parsed for them).
CLAIMS_ATTR = "user.dcfs.work_claims"
# admission_reservations defines the turn kinds, since this module imports
# it and so cannot be imported by it.
TURN_KIND_PREFIX = reservations.TURN_KIND_PREFIX
WAITING_TURN_KIND = reservations.WAITING_TURN_KIND
SESSION_SUFFIX = ".session.json"
# A follow-up row id, as an outage claim names it (docs/plan/followups/).
OUTAGE_ROW = re.compile(r"F[0-9]+")
# Which runs of a turn an outage claim reaches (run_work_claims):
# "row" only those launched for the claim's row, "coordinator" every run of
# the turn that carries it.
ROW_SCOPE = "row"
COORDINATOR_SCOPE = "coordinator"
OUTAGE_SCOPES = (ROW_SCOPE, COORDINATOR_SCOPE)


def main_checkout_of(lane):
    """Returns <main> when lane is <main>/lanes/lane-N, else None.

    The layout of AGENTS.md ("Lane checkouts for agents"); a lane anywhere
    else has no main checkout.
    """
    parent = os.path.dirname(os.path.realpath(lane))
    if os.path.basename(parent) != "lanes":
        return None
    return os.path.dirname(parent)


def f_number(label):
    """The F number a step label dispatches on: the digits right after the
    label's first F ("F1000" of "F1000s3" and "F1000-decide2"), or None when
    there is none (FIX-F5: no digits follow the first F) or the label is no
    string (a hand-edited record)."""
    if not isinstance(label, str):
        return None
    first = label.find("F")
    match = re.match(r"\d+", label[first + 1:]) if first >= 0 else None
    return "F" + match.group(0) if match else None


def run_work_claims(step, parent, claims_json):
    """The work claims the run named `step` (delegated on `parent`) asks
    admission with, as JSON, or None for none (F1001): a turn's work claims
    reach every run the turn starts (DCFS_WORK_CLAIMS), so an outage claim
    of a row neither label names is dropped -- it exempted an unrelated
    worker from pacing -- and the other claims are unchanged. A claim names
    its row in its outage field (a string; claims keeps it when it matches
    OUTAGE_ROW), a label names one as f_number does. An outage claim of
    COORDINATOR_SCOPE (OUTAGE_SCOPES), an outage that covers a whole
    coordinator, stays on every run; admission.outage_row still refuses it
    once expired or when its row is closed. Text admission.py cannot parse
    stays as it is: it carries no claim there (read_claims). The one place
    a claim is dropped for a run: foreman asks admission with it, and a
    deferred launch is ranked with it (blocked_launches)."""
    if not claims_json:
        return None
    try:
        parsed = json.loads(claims_json)
    except ValueError:
        return claims_json
    if not isinstance(parsed, list):
        return claims_json
    rows = set()
    for label in (step, parent):
        if label:
            row = f_number(label)
            if row:
                rows.add(row)
    kept = []
    for claim in parsed:
        if (isinstance(claim, dict)
                and isinstance(claim.get("outage"), str)
                and claim.get("scope") != COORDINATOR_SCOPE
                and claim["outage"] not in rows):
            continue
        kept.append(claim)
    return json.dumps(kept)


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
            # F998: the follow-up row of an outage the work fixes; admission
            # exempts the work from the burn controls while the row is open
            # on main's tip and an OUTAGE row (admission.row_is_open_outage).
            # Its scope, "row" when it names none; a scope that is
            # no known one is a malformed outage field, which drops it.
            if (isinstance(item.get("outage"), str)
                    and OUTAGE_ROW.fullmatch(item["outage"])
                    and item.get("scope", ROW_SCOPE) in OUTAGE_SCOPES):
                claim["outage"] = item["outage"]
                if "scope" in item:
                    claim["scope"] = item["scope"]
            result.append(claim)
    return result


def row_scoped(work):
    """`work` claims with the scope of every outage claim dropped, so each
    reaches only the runs launched for its row (ROW_SCOPE). A claim a turn
    passes on unasked (its own DCFS_WORK_CLAIMS) must not carry a
    coordinator scope to the next coordinator: only the sender who names
    that scope (tell.py --outage-scope) gives it."""
    return [{k: v for k, v in claim.items() if k != "scope"}
            for claim in work]


def read_claims(text):
    try:
        return claims(json.loads(text))
    except (TypeError, ValueError):
        return []


def message_claims(path):
    """The work claims the message at `path` carries, [] for none."""
    try:
        return read_claims(os.getxattr(path, CLAIMS_ATTR).decode("utf-8"))
    except (OSError, UnicodeDecodeError):
        return []


def queued_turns(sessions, pools_of_model, measurements, now, rank_of,
                 exclude=None):
    """The coordinator turns waiting in the inboxes of the sessions in the
    directory `sessions`, as committed work for the scarcity witness: one
    item per pool of the session's model, priced at the measured maximum of
    a waiting turn there (points and service seconds). A session with no
    such measurement is left out, since unknown cost is no evidence that
    preferred work spends the quota; so is the session `exclude` (the turn
    being checked) and one whose state cannot be read. The rank is the best
    of the waiting messages' work claims, else `rank_of(state)`, the
    coordinator's fallback class."""
    try:
        names = sorted(os.listdir(sessions))
    except OSError:
        return []
    skip = os.path.realpath(exclude) if exclude else None
    result = []
    for name in names:
        if not name.endswith(SESSION_SUFFIX):
            continue
        state = os.path.join(sessions, name)
        if os.path.realpath(state) == skip:
            continue
        inbox = state + ".inbox"
        try:
            waiting = sorted(entry for entry in os.listdir(inbox)
                             if not entry.startswith("."))
            with open(state, encoding="utf-8") as stream:
                model = json.load(stream).get("model")
        except (OSError, ValueError, AttributeError):
            continue
        if not waiting or not isinstance(model, str):
            continue
        work = []
        for entry in waiting:
            for claim in message_claims(os.path.join(inbox, entry)):
                if claim not in work:
                    work.append(claim)
        rank = min((claim["priority"] for claim in work),
                   default=rank_of(state))
        for pool in pools_of_model(model):
            sample = reservations.measured_maximum(
                measurements, pool["name"], WAITING_TURN_KIND, now)
            seconds = (sample or {}).get("service_seconds")
            if sample is None or not reservations.points(seconds):
                continue
            result.append({
                "id": state, "pool": pool["name"], "ready": True,
                "committed": True, "work_priority": rank,
                "cost_bound_points": sample["points"],
                "service_seconds": seconds, "eligible_pools": [pool["name"]],
                "work_claims": work, "cost_source": sample["source"]})
    return result


def blocked_launches(records, pools_of_model, blocking, measurements, now,
                     rank_of, claim_seconds=0):
    """The deferred launches `records` that a model mark blocks until a
    named time, as committed work from that time on (F971, Main 514): one
    item per pool of each blocked entry, priced at the measured maximum
    of a job there, not before the mark's `until`. `blocking(entry, now,
    deciding)` is model_chain.Availability.blocking. A mark until cleared
    or an unmeasured cost is no evidence that the work spends the pool
    before its reset, so it holds nothing; nor does a record a sweep is
    relaunching (tried within `claim_seconds`), whose run is the job
    being judged. The rank is the best of the launcher's live work
    claims that reach the record's run (run_work_claims of its step and
    --parent; inherited), else `rank_of(record)`, its launcher class."""
    result = []
    for rec in records:
        tried = rec.get("tried_at")
        if (reservations.points(tried)
                and now.timestamp() - tried < claim_seconds):
            continue
        argv = rec.get("argv") or []
        # A record without labels (made before they were kept) reaches no
        # row-scoped outage claim.
        work = read_claims(run_work_claims(
            rec.get("step"), rec.get("parent"),
            (rec.get("env") or {}).get("DCFS_WORK_CLAIMS")) or "[]")
        rank, _, live = inherited({"work_claims": work}, now)
        if not live:
            rank = rank_of(rec)
        for entry in rec.get("entries") or ():
            mark = blocking(entry, now, "--deciding-review" in argv)
            if mark is None or mark[1].get("until") is None:
                continue
            for pool in pools_of_model(entry):
                sample = reservations.measured_maximum(
                    measurements, pool["name"], "job", now)
                seconds = (sample or {}).get("service_seconds")
                if sample is None or not reservations.points(seconds):
                    continue
                result.append({
                    "id": "deferred:" + rec["id"], "pool": pool["name"],
                    "ready": True, "committed": True,
                    "not_before": mark[1]["until"], "work_priority": rank,
                    "cost_bound_points": sample["points"],
                    "service_seconds": seconds,
                    "eligible_pools": [pool["name"]], "work_claims": live,
                    "cost_source": sample["source"]})
    return result


def inherited(job, now):
    """`job`'s (rank, expiry, live claims) at `now`. The live claims are
    the work claims that can still finish before their expiry. An explicit
    work priority is lowered to the best live claim's priority; otherwise
    the best live claim's priority replaces the class or priority (and with
    no live claim, an invalid work priority, class or priority gives 3).
    Its expiry is the earliest of its own and the live claims' latest
    starts. An expired or unfinishable claim gives nothing, and an
    unreadable expiry of the job is no expiry, never an invented one."""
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
    start = now
    if other.get("not_before") is not None:
        try:
            start = max(now, reservations.instant(other["not_before"]))
        except (ValueError, TypeError, AttributeError):
            return None
    if duration > (expiry - start).total_seconds():
        return None
    item = {"id": other["id"], "priority": rank, "points": cost,
            "service_seconds": duration, "expires_at": expiry.astimezone(
                datetime.timezone.utc).isoformat(),
            "work_claims": inherited_claims}
    if start > now:
        item["not_before"] = start.isoformat()
    return item


def schedule(jobs, now):
    """A serial schedule is a sufficient joint witness on one free slot.
    A job blocked until its `not_before` starts no earlier (F971)."""
    at = now
    result = []
    for job in sorted(jobs, key=lambda item: (item["expires_at"], item["id"])):
        if job.get("not_before") is not None:
            at = max(at, reservations.instant(job["not_before"]))
        if job["service_seconds"] > (
                reservations.instant(job["expires_at"]) - at).total_seconds():
            return None
        end = at + datetime.timedelta(seconds=job["service_seconds"])
        if end > reservations.instant(job["expires_at"]):
            return None
        result.append(dict(job, starts_at=at.isoformat(),
                           ends_at=end.isoformat()))
        at = end
    return result


def scarcity_refusal(pool, history, job, queued, now, ceiling):
    """The preferred-work witness against `job` in `pool`, or None: the
    `queued` jobs that outrank it (inherited), or share its rank with an
    earlier expiry, and can be scheduled to spend before the window's reset
    under `ceiling`, when `job`'s cost or service would displace them. With
    no reading, no reset, a reset already passed or a zero window there is
    no witness: none is invented, and an unknown cost displaces nothing
    (the caller reports it)."""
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
