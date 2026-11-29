# SPDX-License-Identifier: MIT
"""The monthly Anthropic API credit: what our own API runs have spent of it
(plan step F611).

The credit's window is the promotional tranche's own: its grant and its
expiry, as the Console reports them (`bazel run //tools/agents:dashboard_lanes
-- console-balance read --record` writes them beside the ledger,
WINDOW_SUFFIX). Nothing assumes a renewal day or
hour: with no recorded window, or a time outside it, the window is unknown
and every reader and the forwarder refuse
(docs/rules/process/fail-no-answer.md). What is left at the expiry is lost.

The account's own cost report needs an admin key, which this machine
does not have (the standard key's reply to /v1/organizations/cost_report is
401, Main 2026-11-07), so the spend is the cost that api_proxy.py priced
from each reply's usage. The proxy is the ledger's only writer (`record` and
`reserve` are its calls, not commands: a second writer would count a run's
cost twice). Its rows are JSON lines of two kinds: a reservation
(`reserve_usd`, `id`), the most an admitted request can cost, and a cost
(`cost_usd`, with `settles` naming the reservation it closes). The spend is
every cost plus every reservation no cost settles, so a request in flight,
or one whose proxy died, counts at its most. Writers and readers take the
flock beside the ledger (`locked`). The ledger covers only the calls
foreman makes: spend by anything else on the account is not in it. When an
admin key appears, the reader switches to the cost report.

    api_credit.py read

`read` prints one line like the other meters: `month  25.0% used  resets
2026-12-10T00:00:00Z`, the recorded window's end; the percent is the grant
less what remaining_micro says, of the grant. A ledger row that is not
a cost, or a poisoned ledger, is no answer: the reader exits 1 and says so
(docs/rules/process/fail-no-answer.md).

The Console is the authority for what is left (russ, 2026-11-08: "Why are
we calculating our own costs instead of querying the source of truth?"): what
admission reads is the Console's latest reading less what the ledger records
since it (remaining_micro, READING_SUFFIX), and it keeps MARGIN_MICRO back.
The ledger only attributes spend to runs, below a cent; the per-run audit
(api_audit.py) checks that attribution against the Console.

The margin: spend draws the promotion first (a plan's monthly credits are
"Used first", read 2026-11-07 at https://support.claude.com/en/articles/
17154008-monthly-api-credits-for-max-ultra-and-team-plans), and the
purchased balance is never to be reached (russ's standing rule). With the
Console as the authority, a reservation for each call in flight (a bound: a
reply costs at most its reserve) and the per-run audit, the ledger can be
wrong about the spend only by the mispricing of what it admitted since the
last reading the Console confirmed, and by the cent each of the audit's two
readings is off. What it admits since then is held to UNREAD_MAX_MICRO,
MAX_UNAUDITED runs x RUN_MAX_MICRO (the proxy refuses past it, 403 "unread
limit", under the same flock as the admission: runs that overlap share it).
MARGIN_MICRO is UNREAD_MAX_MICRO x MISPRICE + 2 x CENT_MICRO = $54 x 5% + 2
x $0.01 = $2.72 (Main, 2026-11-08: derive it, do not keep $10 by habit).
api_audit_test.py:MarginTest pins the unread limit and the margin at these
values, so a change to either fails until this text is changed with it.

The Console's lag, the first assumption: a reading is confirmed (it restarts
the unread count) only when the ledger has been still for LAG_SETTLE_SECONDS
before it (`quiet`: no cost or reservation that recent, none in flight, no
orphan; a row dated in the future keeps it false until its date), and the
margin is valid only if the Console is current by then, and that the wall
clock tracks real time (a forward step longer than LAG_SETTLE_SECONDS less the
Console's lag, a difference of at least half of LAG_SETTLE_SECONDS on the
assumption, tested by one sample only, that the lag is at most half,
between the last row and a reading would confirm it too soon: the second
assumption, accepted on the host's NTP state, see LAG_SETTLE_MEASURED).
Every reading, in any window, is floored and confirmed by that rule alone:
the floor counts from the last confirmed reading, never above it less the
costs the ledger records since (a bound row's reserve is added back once,
at the first quiet reading, and never above the Console's own reading). A
reading taken sooner
is floored and does not confirm, so a Console that lags, even by a growing
amount, cannot hide a cost or restart the count: what stays unread is
bounded by UNREAD_MAX_MICRO and mispriced by at most MISPRICE of it. A
ledger that overcounts (a bound row, or a price above the truth) is safe
but lossy: the floor keeps it until a quiet reading adds a bound row back,
and an overpriced non-bound row costs credit for the rest of the window:
each quiet reading is the floor, which is below the Console. The
price of the assumption is liveness: under continuous use no reading is
quiet, and the unread limit then refuses until one is (run
HAND_READ after a pause). If the Console lags
longer than LAG_SETTLE_SECONDS the bound rows' add-back is not bounded by
the margin (the model check shows the overdraw), so nothing may be admitted
until the lag is measured: LAG_SETTLE_MEASURED is the date of that
measurement (None closes admission), with LAG_SETTLE_SECONDS at least twice
LAG_SEEN_SECONDS; `admissible` refuses while it is None unless
ledger.jsonl.measuring exists, which the maintainer makes for a measurement run
(unmeasured_text). The model check (api_credit_model_test.py) holds the
contract against a Console that lags by up to half of LAG_SETTLE_SECONDS, and
overdraws at twice it.
RUN_MAX_MICRO is enforced too: a request that would take its run past it is
refused (403, "run limit"), including every outstanding reservation, so
there is no overshoot. RUN_MAX_MICRO is $18: the largest observed Opus run
($2.7869062) plus two maximum reservations ($7.56 each), rounded up to whole
dollars (docs/plan/notes/f1169-run-cap.md, which dates the ledger read).
This allows the observed session cost alongside one request in flight and
the next admission, not unbounded concurrency or session cost;
api_proxy_test.py:MeasuredRunCapTest checks the incident and hard boundary.
MISPRICE remains chosen, not measured: the original three real calls
showed no premium beyond a cent over $0.63 (about 1.6%), against 5%.

Poisoned: when a reply used what the price table lacks, when a reply costs
(or could cost) more than its reserve, or when a ledger write fails, the
proxy writes the reason to the marker beside the ledger (POISON_SUFFIX).
From then on every proxy on that ledger refuses with 503, and `read` exits
1, since the ledger may count less than was spent. (Any other reply whose
usage was not seen whole is charged its reserve, which bounds it, and
poisons nothing: api_proxy.reserve_micro.) A human clears it: read the
reason and the proxy logs, set the ledger right by hand against the
console's usage page (correct or add the cost row of each request in doubt,
keeping one row per line), and only then delete the marker.

An orphan reservation (a request whose proxy died before its cost row)
stays counted at its most, in the unread spend too (an orphan of an earlier
window is dropped with the window's reading), and keeps the audit "busy"
(api_audit.py), so the route ends up refusing for unaudited runs. Settle it
by appending a cost row to the ledger whose `settles` is the reservation's
`id` and whose `cost_usd` is what the usage page shows for that request (the
reserve if unknown, with `"bound": true`), one row on its own line. Then
run `bazel run //tools/agents:dashboard_lanes -- console-balance audit` by
hand: the refusal stays until an audit returns ok, and the unread count
until a reading the Console confirms.
"""

import argparse
import contextlib
import datetime
import fcntl
import json
import math
import os
import stat
import sys
import tempfile
import time

UTC = datetime.timezone.utc
LEDGER = "~/.cache/dcfs/anthropic_api_ledger.jsonl"
TIME_FORMAT = "%Y-%m-%dT%H:%M:%SZ"
# Largest observed Opus run plus two maximum reservations, rounded up to
# dollars: ceil(2.7869062 + 2 * 7.56), docs/plan/notes/f1169-run-cap.md.
# api_proxy enforces this hard spent-or-reserved bound; MISPRICE is chosen.
RUN_MAX_MICRO = 18_000_000
MISPRICE = 0.05
# One cent in micro-dollars, the Console's resolution.
CENT_MICRO = 10_000
# The hand reading that records the Console's balance and window, as a Bazel
# command, since the freeze lets console_balance have no binary (F1218).
HAND_READ = ("bazel run //tools/agents:dashboard_lanes -- "
             "console-balance read --record")
# The worst Console lag seen in the live measurement of 2026-11-09: a charge
# of $0.0404 at 06:04:48Z, shown by the Console (cent resolution) at
# 06:04:57Z, nine seconds later, and unchanged over four later reads to
# 06:09:06Z (docs/plan/notes/console-lag-2026-11-09.md). One sample, and an
# upper bound: the lag may be shorter. A slower page is what the factor of
# two covers; the margin does not (module text, "The Console's lag").
LAG_SEEN_SECONDS = 9
# How long the ledger must have been still before a Console reading is
# taken to be current: the first assumption the margin rests on (module text,
# "The Console's lag"). 120 s is chosen, not measured: the one sample is 9 s
# (LAG_SEEN_SECONDS, 2026-11-09 UTC), and Main accepted 120 s for the first
# land (ruling 186, 2026-11-08). A settle time below the real lag confirms a
# reading before the Console shows the spend; the ledger can then overdraw by
# at most UNREAD_MAX_MICRO and the margin per confirmed reading inside the lag,
# and only bound rows can hide it (api_credit_model_test overdraws at a lag of
# twice the settle time). Never less than twice LAG_SEEN_SECONDS.
LAG_SETTLE_SECONDS = 120
# The date (YYYY-MM-DD, UTC) of the measurement LAG_SETTLE_SECONDS rests on
# (docs/plan/notes/console-lag-2026-11-09.md): one sample, accepted by Main
# for the first land (ruling 186, 2026-11-08 PST); followups row F804 adds
# more. None closes admission, save for a measurement run (MEASURING_SUFFIX).
# The wall clock is accepted on the host's NTP state (timedatectl show:
# NTP=yes, NTPSynchronized=yes, Main 2026-11-08, Kleinrock 2026-11-09T07:18Z).
LAG_SETTLE_MEASURED = "2026-11-09"
# The most the ledger admits since the last reading the Console confirmed:
# MAX_UNAUDITED (api_audit.py) runs at the run limit. api_proxy refuses
# past it.
UNREAD_MAX_MICRO = 3 * RUN_MAX_MICRO
# What admission keeps back of the Console's reading, derived in the module
# docstring ("The margin"); api_audit_test.MarginTest pins the stated value.
MARGIN_MICRO = round(UNREAD_MAX_MICRO * MISPRICE) + 2 * CENT_MICRO
# Beside the ledger: the credit's window, one JSON object with the grant
# (`start`) and the expiry (`end`) of the promotional tranche.
WINDOW_SUFFIX = ".window"
# The Console's latest reading of the promotion left, beside the ledger.
READING_SUFFIX = ".reading"
# Beside the ledger: an empty file the maintainer makes for a run that
# measures the lag, and removes after it (`unmeasured_text`).
MEASURING_SUFFIX = ".measuring"
# The marker is honoured for this long after it was made (its mtime), so one
# forgotten does not open api/ for good: a measurement run is under an hour.
MEASURING_MAX_SECONDS = 4 * 3600
# Beside the ledger: the flock that orders its writers and readers.
LOCK_SUFFIX = ".lock"
# Beside the ledger: the marker of a ledger that may count less than was
# spent, holding the reason. See "Poisoned" in the module text.
POISON_SUFFIX = ".poisoned"


class CreditError(Exception):
    """The spend could not be read; the message is ready to print."""


def parse_time(text):
    return datetime.datetime.strptime(text, TIME_FORMAT).replace(tzinfo=UTC)


def format_time(when):
    return when.strftime(TIME_FORMAT)


def write_window(path, start, end):
    """Records the credit's window, from `start` to `end` (UTC), beside the
    ledger `path`, whole or not at all."""
    with locked(path):
        put_window(path, start, end)


def put_window(path, start, end):
    """write_window under the caller's exclusive lock on the ledger."""
    if not start < end:
        raise CreditError("the window does not end after it starts")
    put_whole(path + WINDOW_SUFFIX,
              {"start": format_time(start), "end": format_time(end)})


def put_whole(target, body):
    """Writes `body` as JSON to `target`, whole or not at all and durably."""
    make_directory(target)
    data = (json.dumps(body) + "\n").encode()
    fd, temp = tempfile.mkstemp(
        dir=os.path.dirname(target), prefix=".window-")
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
    sync_directories(target)


def record_reading(path, start, end, left_micro, read_at, granted_micro=None):
    """Takes a Console reading whole: the credit's window `start` to `end`
    and, as of `read_at`, `left_micro` micro-dollars left of the
    `granted_micro` granted, under one flock. The reading is written first
    and the window after it, each whole or not at all. A reading older than
    the one held changes nothing, the window included, and returns None;
    otherwise it returns True. Within a window a reading is held to what the
    previous one and the ledger leave (below). The reading keeps its window's
    `start`, so the window file's writing after it cannot matter."""
    if not start < end:
        raise CreditError("the window does not end after it starts")
    if read_at.utcoffset() is None:
        raise TypeError("read_at has no UTC offset")
    when = read_at.astimezone(UTC).replace(microsecond=0)
    with locked(path):
        costs, _, _ = read_rows(path)
        try:
            held = reading(path)
        except CreditError:
            held = None
        if held and when < held[1]:
            return None
        held_start = held[3] if held else None
        if held and held_start is None:
            # A reading file from before `start` was kept: the window file
            # says which window it was of, and with neither it is taken as
            # this one (floored, which fails closed).
            try:
                held_start = window(path)[0]
            except CreditError:
                held_start = start
        settled = quiet(path, start, when)
        if held and held_start == start:
            # The promotion only falls within its window, and the Console
            # can lag a run's last costs: a reading never raises what is
            # left above the last confirmed one less the costs the ledger
            # records since it, so a lagged reading cannot erase a cost
            # from both counts.
            base, base_at = confirmation(path)
            since = sum(round(cost * 1e6) for taken, cost in costs
                        if base_at <= taken < when)
            if settled:
                # The Console is current by the assumption in the module
                # text, and shows the truth about a bound row that cost less
                # than its reserve: all of the add-back, once (the next
                # base is this reading), and never above the Console's own
                # reading (the minimum below).
                since -= sum(round(cost * 1e6)
                             for taken, cost in bound_costs(path)
                             if base_at <= taken < when)
            floor = max(0, base - since)
            left_micro = min(left_micro, floor)
            if not settled:
                # The Console may lag: not confirmed, and the unread count
                # stays where the last confirmed reading put it
                # (unread_micro).
                confirmed = (base, base_at)
        elif not settled:
            # No confirmed reading of this window (a new window, none, or
            # none that can be read) and costs the Console may not have
            # shown: taken as if it showed none of them.
            confirmed = (left_micro, start)
            left_micro = max(0, left_micro - sum(
                round(cost * 1e6) for taken, cost in costs
                if start <= taken < when))
        if settled:
            confirmed = (left_micro, when)
        body = {"left_micro": left_micro, "read_at": format_time(when),
                "start": format_time(start),
                "confirmed_left_micro": confirmed[0],
                "confirmed_at": format_time(confirmed[1])}
        if granted_micro is not None:
            body["granted_micro"] = granted_micro
        put_whole(path + READING_SUFFIX, body)
        put_window(path, start, end)
        return True


def quiet(path, start, when):
    """True if the ledger has been still for LAG_SETTLE_SECONDS before
    `when`: no cost or reservation dated after that, and no reservation of
    this window no cost settles (a request in flight, or an orphan: spend
    the Console may not have shown). Called under the lock; a ledger that
    cannot be read raises CreditError, which confirms nothing."""
    costs, reserves, settled = read_rows(path)
    if any(key not in settled and taken >= start
           for key, (taken, _) in reserves.items()):
        return False
    newest = max([taken for taken, _ in costs]
                 + [taken for taken, _ in reserves.values()],
                 default=None)
    return newest is None or newest <= when - datetime.timedelta(
        seconds=LAG_SETTLE_SECONDS)


def reading(path):
    """(left_micro, read_at, granted_micro or None, start or None) of the
    latest Console reading, `start` being its window's, or CreditError."""
    try:
        with open(path + READING_SUFFIX, encoding="utf-8") as f:
            body = json.load(f)
        left, when = body["left_micro"], parse_time(body["read_at"])
        granted = body.get("granted_micro")
        start = body.get("start")
        start = None if start is None else parse_time(start)
    except FileNotFoundError:
        raise CreditError(
            "no Console reading is recorded (%s)" % HAND_READ) from None
    except (OSError, ValueError, TypeError, KeyError):
        raise CreditError("%s is not a reading" % (path + READING_SUFFIX)
                          ) from None
    if (not isinstance(left, int) or isinstance(left, bool) or left < 0
            or not (granted is None or (isinstance(granted, int)
                                        and not isinstance(granted, bool)
                                        and granted > 0))):
        raise CreditError("%s is not a reading" % (path + READING_SUFFIX))
    return left, when, granted, start


def confirmation(path):
    """(left_micro, when) of the last confirmed reading (record_reading: the
    ledger was quiet): the base the floor counts from. It is not the latest
    reading for one taken too soon after a cost. A reading file without it
    is confirmed at its own time and value. A reading file with neither
    `start` nor a window file is floored as of this window;
    HAND_READ writes a whole one."""
    left, read_at, _, _ = reading(path)
    try:
        with open(path + READING_SUFFIX, encoding="utf-8") as f:
            body = json.load(f)
    except (OSError, ValueError):
        raise CreditError("%s is not a reading" % (path + READING_SUFFIX)
                          ) from None
    text, value = body.get("confirmed_at"), body.get("confirmed_left_micro")
    try:
        when = read_at if text is None else min(read_at, parse_time(text))
    except (ValueError, TypeError):
        raise CreditError("%s is not a reading" % (path + READING_SUFFIX)
                          ) from None
    if value is None:
        value = left
    if not isinstance(value, int) or isinstance(value, bool) or value < 0:
        raise CreditError("%s is not a reading" % (path + READING_SUFFIX))
    return value, when


def confirmed_at(path):
    """When the last confirmed reading was taken (`confirmation`)."""
    return confirmation(path)[1]


def remaining_micro(path, now):
    """What is left to admit against at `now`: the Console's latest reading
    less every cost the ledger records from the reading's second on and the
    reserve of every reservation no cost settles. The cost rows before the
    reading are in it already. Admission reads this, not a count of its
    own: the Console is the authority for the balance, the ledger only
    attributes spend to runs (russ, 2026-11-08). A cost the Console has not
    yet counted when the reading is taken, one dated before it, is missed
    until the next reading; record_reading's floor and the audit catch it.
    CreditError when no reading falls in the window `now` is in, and when
    `now` is before the reading (a clock stepped back: nothing is admitted
    until it passes the reading again; api_proxy dates a cost row no
    earlier than the reading for the same reason)."""
    start, _ = period(path, now)
    left, read_at, _, _ = reading(path)
    check_clock(now, read_at)
    if read_at < start:
        raise CreditError(
            "no Console reading is recorded for the credit's current "
            "window (%s)" % HAND_READ)
    return left - held_since(path, read_at, start)


def unread_micro(path, now):
    """What the ledger holds that the Console has not confirmed: every cost
    it records from the last confirmed reading's second on (confirmed_at:
    a reading taken before the ledger was quiet confirms
    nothing, so it cannot restart the count) and the reserve of every
    reservation no cost settles. api_proxy holds it to UNREAD_MAX_MICRO.
    It is more than remaining_micro takes off, which counts from the
    reading itself. CreditError as for remaining_micro."""
    start, _ = period(path, now)
    confirmed = confirmed_at(path)
    check_clock(now, confirmed)
    return held_since(path, confirmed, start)


def check_clock(now, since):
    """CreditError if `now` is before `since`, a reading's time: a clock
    stepped back by D dates the next D of costs before the reading, where
    no count sees them, so nothing is admitted until it catches up."""
    if now < since:
        raise CreditError(
            "the clock (%s) is behind the Console reading it counts from "
            "(%s)" % (format_time(now), format_time(since)))


def held_since(path, since, start):
    """Micro-dollars of the costs the ledger records from `since` on and of
    the reservations no cost settles, dated from the credit window's
    `start` on: an orphan of an earlier window is not this window's."""
    costs, reserves, settled = read_rows(path)
    spent_ = sum(round(cost * 1e6) for when, cost in costs if when >= since)
    held = sum(round(amount * 1e6) for key, (when, amount) in reserves.items()
               if key not in settled and when >= start)
    return spent_ + held


def admissible(path, left, unread, reserve_micro):
    """None if a request reserving `reserve_micro` may be admitted on the
    ledger `path` when remaining_micro says `left` and unread_micro says
    `unread`, else why not: "unmeasured" (LAG_SETTLE_SECONDS is not
    measured, and no measurement run is marked), "unread"
    (UNREAD_MAX_MICRO) or "credit" (MARGIN_MICRO). The proxy and the route
    admit by this, and so does the model test of the whole rule."""
    if not measured(path):
        return "unmeasured"
    if unread + reserve_micro > UNREAD_MAX_MICRO:
        return "unread"
    if left - reserve_micro < MARGIN_MICRO:
        return "credit"
    return None


def measured(path):
    """True if admission is open on the ledger `path`: LAG_SETTLE_MEASURED
    is a date (anything else, a wrong type included, is not a
    measurement), or a measurement run's marker is fresh."""
    if isinstance(LAG_SETTLE_MEASURED, str):
        try:
            datetime.datetime.strptime(LAG_SETTLE_MEASURED, "%Y-%m-%d")
        except ValueError:
            pass
        else:
            return True
    age = marker_age(path)
    return age is not None and 0 <= age <= MEASURING_MAX_SECONDS


def marker_age(path):
    """Seconds since the measuring marker beside `path` was made (negative
    for one dated in the future), or None if there is no regular file with
    one link: a symlink or a hard link to the ledger would stay fresh with
    every append."""
    try:
        made = os.lstat(path + MEASURING_SUFFIX)
    except OSError:
        return None
    if not stat.S_ISREG(made.st_mode) or made.st_nlink != 1:
        return None
    return time.time() - made.st_mtime


def unmeasured_text(path):
    """Why `admissible` says "unmeasured", and the way out."""
    marker = path + MEASURING_SUFFIX
    age = marker_age(path)
    if age is not None or os.path.lexists(marker):
        return (
            "api/ is closed: the measuring marker %s is not valid (it "
            "expired, made more than %d hours ago, or is dated in the "
            "future, or is not a regular file with one link): remove it, "
            "and if the measurement run is not finished make a fresh one "
            "(api_credit.py, LAG_SETTLE_SECONDS)"
            % (marker, MEASURING_MAX_SECONDS // 3600))
    return (
        "api/ is closed: LAG_SETTLE_SECONDS (api_credit.py) is not measured "
        "yet, and the credit's margin rests on it. For a measurement "
        "run, create the empty file %s, read the Console every minute with "
        "`%s` for the length of the lag, then "
        "compare LAG_SEEN_SECONDS and LAG_SETTLE_SECONDS (at least twice "
        "it) in api_credit.py with the lag seen, set LAG_SETTLE_MEASURED "
        "(the date), and remove %s" % (marker, HAND_READ, marker))


def window(path):
    """(start, end) of the credit's recorded window, or CreditError."""
    try:
        with open(path + WINDOW_SUFFIX, encoding="utf-8") as f:
            body = json.load(f)
        start, end = parse_time(body["start"]), parse_time(body["end"])
    except FileNotFoundError:
        raise CreditError(
            "the credit's window is unknown: no Console reading is "
            "recorded (%s)" % HAND_READ) from None
    except (OSError, ValueError, TypeError, KeyError):
        raise CreditError(
            "the credit's window is unknown: %s is not a window"
            % (path + WINDOW_SUFFIX)) from None
    if not start < end:
        raise CreditError(
            "the credit's window is unknown: %s ends before it starts"
            % (path + WINDOW_SUFFIX))
    return start, end


def period(path, now):
    """(start, end) of the credit's window, which must hold `now`."""
    start, end = window(path)
    if not start <= now < end:
        raise CreditError(
            "the credit's window (%s to %s) does not hold %s: read the "
            "Console again (%s)"
            % (format_time(start), format_time(end), format_time(now),
               HAND_READ))
    return start, end


@contextlib.contextmanager
def locked(path, shared=False):
    """Holds a flock on the file LOCK_SUFFIX names beside the ledger `path`,
    exclusive unless `shared`. It waits, with no timeout, for the holder to
    let go: the kernel releases a flock when its descriptor closes, also
    when its holder dies (flock(2),
    https://man7.org/linux/man-pages/man2/flock.2.html; Python's
    fcntl.flock blocks without LOCK_NB,
    https://docs.python.org/3/library/fcntl.html#fcntl.flock)."""
    make_directory(path)
    fd = os.open(path + LOCK_SUFFIX, os.O_RDWR | os.O_CREAT, 0o644)
    try:
        fcntl.flock(fd, fcntl.LOCK_SH if shared else fcntl.LOCK_EX)
        yield
    finally:
        os.close(fd)


def is_dollars(value):
    """True if `value` is a finite, non-negative JSON number."""
    return (isinstance(value, (int, float)) and not isinstance(value, bool)
            and math.isfinite(value) and value >= 0)


def read_rows(path):
    """The ledger as (costs, reserves, settled): costs and reserves are
    lists of (time, dollars), reserves keyed by id, and settled is the set
    of the ids a cost row settles."""
    try:
        with open(path, encoding="utf-8") as f:
            lines = f.readlines()
    except FileNotFoundError:
        return [], {}, set()
    except (OSError, UnicodeDecodeError) as e:
        raise CreditError(
            "cannot read %s: %s" % (path, type(e).__name__)) from None
    costs, reserves, settled = [], {}, set()
    for number, line in enumerate(lines, 1):
        try:
            row = json.loads(line)
            when = parse_time(row["when"])
            kind = "reserve_usd" if "reserve_usd" in row else "cost_usd"
            amount = row[kind]
            key = row["id"] if kind == "reserve_usd" else row.get("settles")
        except (ValueError, TypeError, KeyError):
            raise CreditError(
                "%s line %d is not a cost row" % (path, number)) from None
        if not is_dollars(amount):
            raise CreditError("%s line %d: %s is not a number of dollars"
                              % (path, number, kind))
        amount = float(amount)
        if not isinstance(key, str) and (kind == "reserve_usd"
                                         or key is not None):
            raise CreditError("%s line %d: the reservation id is not a "
                              "string" % (path, number))
        if kind == "reserve_usd":
            reserves[key] = (when, amount)
        else:
            costs.append((when, amount))
            if key is not None:
                settled.add(key)
    return costs, reserves, settled


def bound_costs(path):
    """The (time, dollars) of the cost rows marked `bound`, which are also
    among read_rows' costs."""
    read_rows(path)
    try:
        with open(path, encoding="utf-8") as f:
            rows = [json.loads(line) for line in f]
    except FileNotFoundError:
        return []
    return [(parse_time(row["when"]), float(row["cost_usd"]))
            for row in rows if row.get("bound") is True and "cost_usd" in row]


def settled_at(path):
    """{reservation id: when its cost row was written}."""
    read_rows(path)
    try:
        with open(path, encoding="utf-8") as f:
            rows = [json.loads(line) for line in f]
    except FileNotFoundError:
        return {}
    return {row["settles"]: parse_time(row["when"]) for row in rows
            if "cost_usd" in row and row.get("settles") is not None}


def spent(path, start, end):
    """Dollars the ledger records from `start` up to `end`: every cost, and
    the reserve of each reservation that no cost settles (a request in
    flight, or one whose proxy died: the most it could cost stays
    counted)."""
    costs, reserves, settled = read_rows(path)
    open_reserves = [entry for key, entry in reserves.items()
                     if key not in settled]
    return sum(cost for when, cost in costs + open_reserves
               if start <= when < end)


def sync_directories(path):
    """fsyncs each directory that holds the real path of `path`, its own
    first, up to the root: a file synced is durable only once its directory
    entry is, and that directory's own entry, up to the root (fsync(2):
    syncing a file does not sync its directory entry;
    https://man7.org/linux/man-pages/man2/fsync.2.html). The real path, so
    the entry of a symlink's target is synced where it is; a symlink on the
    way is the human's who made it. Nothing is taken of a directory that
    was there before: another writer may have made it, or created the
    ledger, and died or failed before it synced them
    (api_proxy_test.py:ReserveTest's
    test_a_directory_another_writer_made_is_durable_too and
    test_a_ledger_a_writer_left_unsynced_is_durable_too). A directory with
    nothing new to write is cheap to sync: about 10 microseconds each on
    the maintainer's machine, measured 2026-11-07.

    Each directory is opened to be synced, so the proxy must be able to
    read every directory above the ledger: one it can only search fails
    here, after the row is written, and the proxy poisons the ledger."""
    head = os.path.realpath(path)
    # realpath gives one leading slash, so the walk ends at "/". The guard
    # is dirname's fixed point, not "/", so that no spelling of the root
    # can make it spin: each step makes head shorter, or ends the walk.
    while os.path.dirname(head) != head:
        head = os.path.dirname(head)
        fd = os.open(head, os.O_RDONLY | os.O_DIRECTORY)
        try:
            os.fsync(fd)
        finally:
            os.close(fd)


def run_spent(path, run):
    """Dollars the run named `run` cost: every cost row of that run, and the
    reserve of each of its reservations no cost settles, at its most. The
    ledger is read under the shared lock, so no writer's row is torn under
    the read, and read_rows checks every row first, so a bad row is a
    CreditError."""
    with locked(path, shared=True):
        return run_spent_locked(path, run)


def run_spent_locked(path, run):
    """run_spent under the caller's lock on the ledger."""
    read_rows(path)
    try:
        with open(path, encoding="utf-8") as f:
            rows = [json.loads(line) for line in f]
    except FileNotFoundError:
        return 0.0
    except (OSError, ValueError) as e:
        raise CreditError(
            "cannot read %s: %s" % (path, type(e).__name__)) from None
    mine = [row for row in rows if row.get("run") == run]
    settled = {row["settles"] for row in mine
               if row.get("settles") is not None}
    return float(sum(
        row["cost_usd"] if "cost_usd" in row
        else row["reserve_usd"] if row["id"] not in settled else 0.0
        for row in mine))


def make_directory(path):
    """Makes the directory that holds `path`, and any parent it lacks; the
    writer that relies on them syncs them (sync_directories)."""
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)


def append(path, row):
    """Appends one row to the ledger with one write, synced with every
    directory on its path before it returns: a reservation is durable
    before its request goes upstream."""
    make_directory(path)
    line = (json.dumps(row, sort_keys=True) + "\n").encode()
    # One write on an O_APPEND descriptor: concurrent writers do not
    # interleave. A short write leaves a torn row, which the reader refuses.
    fd = os.open(path, os.O_WRONLY | os.O_APPEND | os.O_CREAT, 0o644)
    try:
        if os.write(fd, line) != len(line):
            raise CreditError("a short write to the ledger")
        os.fsync(fd)
    finally:
        os.close(fd)
    sync_directories(path)


def reserve(path, when, model, reserve_usd, run, key):
    """Appends a reservation: `reserve_usd` counts as spent until a cost row
    settles `key`. Only api_proxy.py calls it, under `locked`."""
    if not is_dollars(reserve_usd):
        raise CreditError("reserve_usd is not a number of dollars")
    append(path, {"when": format_time(when), "model": model,
                  "reserve_usd": reserve_usd, "run": run, "id": key})


def record(path, when, model, cost_usd, run, settles=None, bound=False):
    """Appends one reply's cost, which settles the reservation `settles`.
    `bound` marks a cost charged as the most the request could have cost,
    because its usage was not seen: what it really cost is anywhere from
    nothing to that (api_audit.py counts it at most, never at least). Only
    api_proxy.py calls it."""
    if not is_dollars(cost_usd):
        raise CreditError("cost_usd is not a number of dollars")
    row = {"when": format_time(when), "model": model, "cost_usd": cost_usd,
           "run": run}
    if settles is not None:
        row["settles"] = settles
    if bound:
        row["bound"] = True
    append(path, row)


def poison(path, reason):
    """Marks the ledger `path` as one that may count less than was spent.
    The first reason stays; the marker stays until a human deletes it."""
    make_directory(path)
    data = (reason + "\n").encode()
    try:
        fd = os.open(path + POISON_SUFFIX,
                     os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o644)
    except FileExistsError:
        return
    try:
        if os.write(fd, data) != len(data):
            raise CreditError("a short write to the poison marker")
        os.fsync(fd)
    finally:
        os.close(fd)
    sync_directories(path)


def poisoned(path):
    """The reason the ledger `path` is poisoned, or None."""
    try:
        with open(path + POISON_SUFFIX, encoding="utf-8") as f:
            return f.read().strip() or "the poison marker is empty"
    except FileNotFoundError:
        return None
    except (OSError, UnicodeDecodeError):
        return "the poison marker cannot be read"


def main(argv, stdout=sys.stdout, stderr=sys.stderr):
    parser = argparse.ArgumentParser(
        prog="api_credit", description=__doc__.split("\n")[0])
    sub = parser.add_subparsers(dest="command", required=True)
    command = sub.add_parser("read")
    command.add_argument("--ledger", default=LEDGER)
    command.add_argument("--now", help="a UTC time, for tests")
    try:
        with contextlib.redirect_stdout(stdout), \
                contextlib.redirect_stderr(stderr):
            args = parser.parse_args(argv)
    except SystemExit as e:
        return e.code
    now = (parse_time(args.now) if args.now
           else datetime.datetime.now(UTC))
    ledger = os.path.expanduser(args.ledger)
    try:
        with locked(ledger, shared=True):
            reason = poisoned(ledger)
            if reason:
                raise CreditError(
                    "the ledger is poisoned (%s): see %s" % (
                        reason, ledger + POISON_SUFFIX))
            start, end = period(ledger, now)
            left = remaining_micro(ledger, now)
            granted = reading(ledger)[2]
            if granted is None:
                raise CreditError(
                    "the Console reading records no grant (console_balance."
                    "py read --record)")
    except CreditError as e:
        stderr.write("api_credit: %s\n" % e)
        return 1
    stdout.write("month  %.1f%% used  resets %s\n"
                 % (100.0 * (granted - left) / granted, format_time(end)))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
