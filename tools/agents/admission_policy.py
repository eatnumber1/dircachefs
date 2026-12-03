# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Work claims and the rank they give a job in admission's waiting set.

A claim carries a priority, and optionally an expiry and the follow-up row
of an outage, from the message that asks for work to the runs it starts.
The rank orders the waiting set's walk (inherited); it exempts no job from
any check.
"""

import datetime
import json
import os
import re

import admission_reservations as reservations

# The extended attribute a queued message's work claims travel in
# (foreman_session.queue writes it; message text is never parsed for them).
CLAIMS_ATTR = "user.dcfs.work_claims"
# admission_reservations defines the waiting turn's kind, since this module
# imports it and so cannot be imported by it.
WAITING_TURN_KIND = reservations.WAITING_TURN_KIND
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
    of a row neither label names is dropped, and the other claims are
    unchanged. A claim names its row in its outage field (a string; claims
    keeps it when it matches OUTAGE_ROW), a label names one as f_number
    does. An outage claim of COORDINATOR_SCOPE (OUTAGE_SCOPES), an outage
    that covers a whole coordinator, stays on every run. Text admission.py
    cannot parse stays as it is: it carries no claim there (read_claims).
    The one place a claim is dropped for a run: foreman asks admission
    with it."""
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
            # F998: the follow-up row of an outage the work fixes, and its
            # scope, "row" when it names none; a scope that is no known one
            # is a malformed outage field, which drops it.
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


