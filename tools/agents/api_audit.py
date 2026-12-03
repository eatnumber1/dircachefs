# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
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
it still short and both audits are quiet (api_credit.quiet: the ledger was
still for LAG_SETTLE_SECONDS before them), since the Console can lag a run's
usage by that long; a short audit sooner is busy, not judged, and counts
toward nothing.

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
an audit that reads the Console and returns baseline or ok clears the count
(busy, short and stale keep it); at MAX_UNAUDITED the route refuses, naming
the last verdict, since a route nothing checks would run on faith. The usual
cause is no pause since the last run: an audit or a baseline inside
LAG_SETTLE_SECONDS of the ledger's newest row is busy (the Console may
lag), so run `bazel run //tools/agents:dashboard_lanes -- console-balance
audit` by hand after a pause. A busy
verdict that never clears is an orphan reservation, a request whose proxy
died: api_credit.py says how to settle it, and the hand-run audit that
returns ok (or baseline) is the last step.
"""

import collections
import contextlib
import json
import os
import tempfile

import api_credit

AUDIT_SUFFIX = ".audit"
# The hand audit that clears the refusal (README.md, "console_balance"); a
# Bazel command, since the freeze lets console_balance have no binary (F1218).
HAND_AUDIT = ("bazel run //tools/agents:dashboard_lanes -- "
              "console-balance audit")
# One cent in micro-dollars, the Console's resolution.
CENT_MICRO = api_credit.CENT_MICRO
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
                and all(isinstance(base.get(key, 0), int)
                        and not isinstance(base.get(key, 0), bool)
                        for key in ("bound_micro", "slack_micro"))
                and all(isinstance(base.get(key), str)
                        for key in ("read_at", "start"))))):
        raise api_credit.CreditError("the audit state is malformed")
    last = state.get("last")
    if not (last is None or (isinstance(last, dict) and all(
            isinstance(last.get(key), str) for key in ("status", "text")))):
        raise api_credit.CreditError("the audit state is malformed")
    try:
        for key in ("read_at", "start"):
            if base is not None:
                api_credit.parse_time(base[key])
    except ValueError:
        raise api_credit.CreditError("the audit state is malformed"
                                     ) from None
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


def spend(ledger, start, end, read_at):
    """(settled, bound, open) micro-dollars the ledger records in [start,
    end): the costs dated before `read_at` of the requests that finished
    (a later one is not in the Console's reading), those charged as a bound
    (api_credit.record: they are at most that, not exactly) apart, and the
    reserve of each request in flight to the reading: none settles it, or
    its cost is dated at or after `read_at`. (An old ledger's correction
    rows, from the reconcile this replaced, stay in the settled sum; they
    were all written before the first baseline and cancel in every
    difference.)"""
    costs, reserves, settled = api_credit.read_rows(ledger)
    bounds = api_credit.bound_costs(ledger)
    held = sum(micro(c) for when, c in bounds if start <= when < read_at)
    done = sum(micro(c) for when, c in costs
               if start <= when < read_at) - held
    when_settled = api_credit.settled_at(ledger)
    # In flight to the reading: no cost yet, or a cost written at or after
    # it, which the Console may or may not have counted.
    open_ = sum(micro(a) for key, (when, a) in reserves.items()
                if start <= when < end and (
                    key not in settled
                    or (when < read_at <= when_settled[key])))
    return done, held, open_


def dollars(amount_micro):
    return "$%.4f" % (amount_micro / 1e6)


def audit(ledger, start, end, left_micro, read_at):
    """Judges the Console's reading (`left_micro` of the promotion left at
    `read_at`, in the credit window [start, end)) against the ledger, under
    its lock, and returns a Verdict: baseline (the first reading, or the
    window changed), ok, busy (a request is in flight, or the ledger is
    within its settle time and the Console may still lag), short (waiting
    for the Console to catch up), stale (older than the baseline) or
    poisoned."""
    with api_credit.locked(ledger):
        state = load(ledger)
        done, held, open_ = spend(ledger, start, end, min(end, read_at))
        base = state["baseline"]
        stamp = api_credit.format_time(read_at)
        fresh = {"left_micro": left_micro, "settled_micro": done,
                 "bound_micro": held, "read_at": stamp,
                 "start": api_credit.format_time(start)}
        if open_:
            # An open reserve lets any drop pass as spend still to come, so
            # a mispricing could never show: judge nothing, not even a
            # first reading, and leave the run counted as unaudited.
            return noted(ledger, state, Verdict(
                "busy", "a request is in flight: not judged"))
        if base is None or base["start"] != fresh["start"]:
            if not api_credit.quiet(ledger, start, read_at):
                # A baseline the Console still lags would make the next
                # drop larger than the ledger's cost: wait for a quiet one.
                return noted(ledger, state, Verdict(
                    "busy", "within the ledger's settle time the Console "
                    "may lag: no baseline yet"))
            return noted(ledger, dict(state, baseline=fresh, short=False,
                                      unaudited=0), Verdict(
                "baseline", "baseline %s left at %s"
                % (dollars(left_micro), stamp)))
        if read_at <= api_credit.parse_time(base["read_at"]):
            return noted(ledger, state, Verdict(
                "stale", "a reading older than the baseline"))
        drop = base["left_micro"] - left_micro
        least = done - base["settled_micro"]
        # What bound rows may still hide: those since the baseline and the
        # slack the last audit left of the rows before it (a bound row's
        # cost can reach the Console one audit late, and no later: the
        # bound counts audits, not time).
        fresh_bound = held - base.get("bound_micro", 0)
        slack = base.get("slack_micro", 0) + fresh_bound
        most = least + slack
        interval = "since %s the Console fell %s and the ledger spent %s" \
            % (base["read_at"], dollars(drop), dollars(least))
        if drop - most > CENT_MICRO:
            reason = ("the Console's balance fell by more than the ledger "
                      "counts: " + interval + " (at most %s; api_audit.py)"
                      % dollars(most))
            api_credit.poison(ledger, reason)
            return noted(ledger, state, Verdict("poisoned", reason))
        if least - drop > CENT_MICRO:
            if not api_credit.quiet(ledger, start, read_at):
                # The Console may lag by up to LAG_SETTLE_SECONDS
                # (api_credit.py, the first assumption): a short drop is no
                # evidence before then, and does not count toward two.
                return noted(ledger, state, Verdict(
                    "busy", "the Console has not yet shown the ledger's "
                    "cost, within its settle time: not judged. " + interval))
            if state["short"]:
                reason = ("the Console's balance has stayed short of the "
                          "ledger's cost over two audits: " + interval
                          + " (api_audit.py)")
                api_credit.poison(ledger, reason)
                return noted(ledger, state, Verdict("poisoned", reason))
            return noted(ledger, dict(state, short=True), Verdict(
                "short", "the Console has not yet shown the ledger's "
                "cost: " + interval))
        if not api_credit.quiet(ledger, start, read_at):
            return noted(ledger, state, Verdict(
                "busy", "within the ledger's settle time the Console may "
                "lag: the baseline stays. " + interval))
        # The slack carried on is what this interval's own bound rows did
        # not use: slack from before it expires after this audit.
        fresh["slack_micro"] = min(
            fresh_bound, max(0, slack - max(0, drop - least)))
        return noted(ledger, dict(state, baseline=fresh, short=False,
                                  unaudited=0), Verdict("ok", interval))


def noted(ledger, state, verdict):
    """Stores `state` with `verdict` as the last one, which the refusal
    names, and returns it."""
    store(ledger, dict(state, last={"status": verdict.status,
                                    "text": verdict.text}))
    return verdict


def note_unaudited(ledger):
    """Counts a run as unaudited, from the start of its route."""
    with api_credit.locked(ledger):
        state = load(ledger)
        state["unaudited"] += 1
        store(ledger, state)


def refusal(ledger):
    """Why the route refuses for unaudited runs, or None."""
    state = load(ledger)
    unaudited = state["unaudited"]
    if unaudited >= MAX_UNAUDITED:
        last = state.get("last")
        why = ("last audit: %s, %s" % (last["status"], last["text"])
               if last else "no audit has judged a run yet")
        return ("the last %d API runs were not audited against the Console "
                "(%s): not starting; only `%s` run by hand and returning "
                "ok or baseline clears it, after the "
                "cause (a settled orphan reservation, a login, or a pause of "
                "%d minutes with no run, after which the ledger is quiet) "
                "is fixed"
                % (unaudited, why, HAND_AUDIT,
                   api_credit.LAG_SETTLE_SECONDS // 60))
    return None
