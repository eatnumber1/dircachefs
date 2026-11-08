# SPDX-License-Identifier: MIT
"""The audit of the API credit ledger against the Console, after each API
run (plan step F633).

api_proxy.py prices every reply from its usage, and the table it prices
from is read, not measured: a feature that costs more than the table says
(a beta, a tier) would drain the credit faster than the ledger counts. The
Console is the other count. After a run, `console_balance.py audit` reads the
promotional tranche's remaining dollars and `audit` compares the Console's
drop since the last audited reading with the ledger's cost over the same
interval. A drop more than a cent above the most the ledger could have
spent poisons the route (api_credit.poison): the ledger undercounts, and the
credit may be spent faster than the ledger shows. A drop more than a cent
below the least it spent poisons it too, but only when the next audit finds
it still short, since the Console can lag a run's usage by a moment.

Why a cent: the Console reports whole cents. Each reading is the true
balance rounded or truncated to a cent, so it is off by less than a cent
(half a cent each way when rounded; less than a cent, always the same sign,
when truncated). The difference of two readings is therefore off by less
than a cent, and a gap of more than a cent between that difference and the
ledger's cost is real, not rounding (Main, 2026-11-08). A gap of exactly one
cent can still be rounding.

The same reading is also recorded beside the ledger (api_credit.
record_reading), which is what admission reads: the Console is the authority
for what is left, and this audit checks that the ledger's attribution of
spend to runs agrees with it (russ, 2026-11-08).

The state is one JSON file beside the ledger (AUDIT_SUFFIX), written whole
or not at all under the ledger's lock. The baseline moves only when an audit
matches. A run is counted as unaudited when its route starts
(note_unaudited), so one that dies before its audit stays counted, and only
an audit that reads the Console and judges clears the count; at
MAX_UNAUDITED the route refuses, since a route nothing
checks would run on faith.
"""

import collections
import contextlib
import json
import os
import tempfile

import api_credit

AUDIT_SUFFIX = ".audit"
# One cent in micro-dollars, the Console's resolution.
CENT_MICRO = 10_000
# Chosen: three runs without a Console reading in a row stop the route. A
# session cookie lasts days, so a few runs of grace cover a moment's outage.
MAX_UNAUDITED = 3

Verdict = collections.namedtuple("Verdict", "status text")


def load(ledger):
    """The audit state of `ledger`, or an empty one."""
    try:
        with open(ledger + AUDIT_SUFFIX, encoding="utf-8") as f:
            state = json.load(f)
    except FileNotFoundError:
        return {"baseline": None, "short": False, "unaudited": 0}
    except (OSError, ValueError) as e:
        raise api_credit.CreditError(
            "cannot read the audit state: %s" % type(e).__name__) from None
    base = state.get("baseline") if isinstance(state, dict) else None
    if (not isinstance(state, dict)
            or not isinstance(state.get("unaudited"), int)
            or isinstance(state.get("unaudited"), bool)
            or not isinstance(state.get("short"), bool)
            or not (base is None or (
                isinstance(base, dict)
                and all(isinstance(base.get(key), int)
                        and not isinstance(base.get(key), bool)
                        for key in ("left_micro", "settled_micro"))
                and all(isinstance(base.get(key), str)
                        for key in ("read_at", "start"))))):
        raise api_credit.CreditError("the audit state is malformed")
    return state


def store(ledger, state):
    """Writes the state whole or not at all, synced like the window file."""
    target = ledger + AUDIT_SUFFIX
    api_credit.make_directory(target)
    data = (json.dumps(state, sort_keys=True) + "\n").encode()
    fd, temp = tempfile.mkstemp(
        dir=os.path.dirname(os.path.abspath(target)), prefix=".audit-")
    try:
        with os.fdopen(fd, "wb") as out:
            out.write(data)
            out.flush()
            os.fsync(out.fileno())
        os.replace(temp, target)
    except BaseException:
        with contextlib.suppress(FileNotFoundError):
            os.unlink(temp)
        raise
    api_credit.sync_directories(target)


def micro(dollars):
    return round(dollars * 1e6)


def spend(ledger, start, end):
    """(settled, open) micro-dollars the ledger records in [start, end): the
    costs of the requests that finished, and the reserve of each request no
    cost settles. (An old ledger's correction rows, from the reconcile this
    replaced, stay in the settled sum; they were all written before the first
    baseline and cancel in every difference.)"""
    costs, reserves, settled = api_credit.read_rows(ledger)
    done = sum(micro(c) for when, c in costs if start <= when < end)
    open_ = sum(micro(a) for key, (when, a) in reserves.items()
                if key not in settled and start <= when < end)
    return done, open_


def dollars(amount_micro):
    return "$%.4f" % (amount_micro / 1e6)


def audit(ledger, start, end, left_micro, read_at):
    """Judges the Console's reading (`left_micro` of the promotion left at
    `read_at`, in the credit window [start, end)) against the ledger, under
    its lock, and returns a Verdict: baseline (the first reading, or the
    window changed), ok, busy (a request is in flight), short (waiting for
    the Console to catch up), stale (older than the baseline) or poisoned."""
    with api_credit.locked(ledger):
        state = load(ledger)
        done, open_ = spend(ledger, start, end)
        base = state["baseline"]
        stamp = api_credit.format_time(read_at)
        fresh = {"left_micro": left_micro, "settled_micro": done,
                 "read_at": stamp, "start": api_credit.format_time(start)}
        if base is None or base["start"] != fresh["start"]:
            store(ledger, dict(state, baseline=fresh, short=False,
                               unaudited=0))
            return Verdict("baseline", "baseline %s left at %s"
                           % (dollars(left_micro), stamp))
        if read_at <= api_credit.parse_time(base["read_at"]):
            return Verdict("stale", "a reading older than the baseline")
        if open_:
            # An open reserve lets any drop pass as spend still to come, so
            # a mispricing could never show: judge nothing, and leave the
            # run counted as unaudited.
            return Verdict("busy", "a request is in flight: not judged")
        drop = base["left_micro"] - left_micro
        least = done - base["settled_micro"]
        most = least + open_
        interval = "since %s the Console fell %s and the ledger spent %s" \
            % (base["read_at"], dollars(drop), dollars(least))
        if drop - most > CENT_MICRO:
            reason = ("the Console's balance fell by more than the ledger "
                      "counts: " + interval + " (at most %s with open "
                      "reservations; api_audit.py)" % dollars(most))
            api_credit.poison(ledger, reason)
            return Verdict("poisoned", reason)
        if least - drop > CENT_MICRO:
            if state["short"]:
                reason = ("the Console's balance has stayed short of the "
                          "ledger's cost over two audits: " + interval
                          + " (api_audit.py)")
                api_credit.poison(ledger, reason)
                return Verdict("poisoned", reason)
            store(ledger, dict(state, short=True))
            return Verdict("short", "the Console has not yet shown the "
                           "ledger's cost: " + interval)
        store(ledger, dict(state, baseline=fresh, short=False, unaudited=0))
        return Verdict("ok", interval)


def note_unaudited(ledger):
    """Counts a run as unaudited, from the start of its route."""
    with api_credit.locked(ledger):
        state = load(ledger)
        state["unaudited"] += 1
        store(ledger, state)


def refusal(ledger):
    """Why the route refuses for unaudited runs, or None."""
    unaudited = load(ledger)["unaudited"]
    if unaudited >= MAX_UNAUDITED:
        return ("the last %d API runs were not audited against the Console "
                "(console_balance.py audit could not read it): not starting"
                % unaudited)
    return None
