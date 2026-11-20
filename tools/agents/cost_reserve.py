# SPDX-License-Identifier: MIT
"""What a perishable pool keeps for deciding reviews until its reset.

    cost_model.py reserve POOL [--days N] [--state FILE] [--json]

A weekly pool that resets unspent is lost, so it is spent fully, in bursts as
the work comes. What must never happen is running out of what only that pool
can do. The deciding reviewer is usually of another family than the author
(the rules reviewer is Opus), so Claude-written code needs Kimi or DeepSeek
on the Go plan, and with Go gone merges block or fall back to a Claude pool
that is nearly spent (russ and the orchestrator, 2026-10-24, when the Go
week went from 6% to 100% in under eight hours). So the pool keeps a
reserve:

    reserve = min(queue steps, merge rate x days to reset)
              x points per deciding review on the pool

    free to spend = remaining - reserve

A job that is not a deciding review is refused when the remaining points less
its expected cost would fall below the reserve. A deciding review is refused
only when the pool has nothing left. The functions take plain values and read
no file; cost_model.py finds them and foreman.py and the dashboard use them.
See README.md in this directory, "cost_model reserve".
"""

import datetime
import os
import sys

# python3 -I does not put the script's directory on sys.path.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dashboard_base as base  # noqa: E402
import pool_price  # noqa: E402
import quota_share  # noqa: E402

DAY = datetime.timedelta(days=1)

# The pool whose reserve foreman.py gates on.
GO_POOL = quota_share.GO_WEEK

OPEN = "open"
REVIEWS_ONLY = "reviews only"
CLOSED = "closed"
# The exit status of `cost_model.py reserve`, for a script to test (russ and
# the orchestrator, 2026-10-24: "0 = may spend, 10 = only deciding reviews,
# 11 = nothing"). 10 is also what go-feeder's drive.sh exits on a usage
# limit, so it reads the same there.
EXIT_OPEN = 0
EXIT_REVIEWS_ONLY = 10
EXIT_CLOSED = 11
STATE_EXIT = {OPEN: EXIT_OPEN, REVIEWS_ONLY: EXIT_REVIEWS_ONLY,
              CLOSED: EXIT_CLOSED}

# A mean of fewer measurements than this is not trusted: the pool's own
# figure is replaced by the default (russ, 2026-10-24: "if there aren't enough
# measurements, say so and use a stated, cited default"). Three is the least
# that gives a mean any spread to hide: a chosen bound with no outside source.
MIN_MEASURED = 3
# Points of the Go week one deciding review drew. Measured on 2026-10-24: the
# two kimi-k3 read-only reviews review-25.119b and review-25.27-land (dispatch
# ledger, about 300 s each, ending 17:34:38Z and 17:34:47Z) ran side by side
# while the Go week meter rose from 77.8% at 17:30:04Z to 92.3% at 17:34:48Z
# (the dashboard's week readings): 14.5 points for two reviews. Any other
# work in those minutes is counted in, which makes it an upper figure.
DEFAULT_REVIEW_POINTS = 7.2
# Points of the Go week one session that is not a review drew. Measured on
# 2026-10-24: a claude-haiku-5-5 worker (726,150 tokens, ledger
# row of 15:06:05Z) with the meter at 62.1% at 15:03:05Z and 63.5% at
# 15:06:07Z, the only Go work in those minutes.
DEFAULT_JOB_POINTS = 1.4
DEFAULT_POINTS = {
    GO_POOL: {
        "review": DEFAULT_REVIEW_POINTS,
        "job": DEFAULT_JOB_POINTS,
    },
}
# The five-hour window is full enough to refuse every job at this percent
# (russ and the orchestrator, 2026-10-24: "refuse when it's at 95% or
# more").
FIVE_HOUR_CLOSED_PCT = 95.0
# The spend rate is the rise of the pool over the last six hours of readings:
# short enough to follow a burst, long enough to hold several of the meter's
# readings (a chosen display bound with no outside source; the Go meter was
# read about every 16 minutes on 2026-10-24).
RATE_LOOKBACK = datetime.timedelta(hours=6)
# The forecast looks for the crossing at this many equal steps from now to the
# reset: hourly over the Go week's two days, finer than the chart can draw.
FORECAST_STEPS = 48
# How long a closed gate holds when the time it reopens is not known (a
# five-hour window that has not begun has no reset time, and a pool with no
# reading has none): the length of the Go plan's shortest window, named
# "fiveHour" (opencode_go.WINDOWS). The gate is read again after it.
UNKNOWN_REOPEN = datetime.timedelta(hours=5)


def pct_text(value):
    return "%g" % round(value, 1)


def _figures(jobs, pool, reviews):
    return [j.pct for j in jobs
            if j.pool == pool and (j.role == "review") == reviews
            and j.pct is not None]


def points(figures, default, what, pool):
    """{"points", "measured", "source", "why"}: the mean of `figures` where
    there are MIN_MEASURED, else `default` (None: no figure)."""
    n = len(figures)
    if n >= MIN_MEASURED:
        return {"points": sum(figures) / n, "measured": n,
                "source": "measured",
                "why": "mean of %d measured %s on %s" % (n, what, pool)}
    lack = "%d of %d %s measured on %s" % (n, MIN_MEASURED, what, pool)
    if default is None:
        return {"points": None, "measured": n, "source": "none",
                "why": lack + ", and no default for this pool"}
    return {"points": default, "measured": n, "source": "default",
            "why": lack + "; default %s points (cost_reserve.py)"
            % pct_text(default)}


def review_points(jobs, pool):
    """Points of `pool`'s week one deciding review draws: `jobs` are
    cost_data.Job with their pct; the reviews are those of role review."""
    default = DEFAULT_POINTS.get(pool, {}).get("review")
    return points(_figures(jobs, pool, True), default, "reviews", pool)


def job_points(jobs, pool):
    """Points one session that is not a review draws, the same way."""
    default = DEFAULT_POINTS.get(pool, {}).get("job")
    return points(_figures(jobs, pool, False), default, "jobs", pool)


def merges_at(entry, when):
    """The merges expected from `when` to the entry's reset: the merge rate
    times the days left, at most the steps the queue has."""
    days = max(0.0, (base.parse_time(entry["resets"]) - when) / DAY)
    merges = entry["merge_rate"] * days
    if entry["queue_steps"] is not None:
        merges = min(entry["queue_steps"], merges)
    return merges


def reserve_at(entry, when):
    """The points the entry's pool keeps for deciding reviews at `when`: the
    expected merges from then to the reset times the points per review,
    never more than the pool holds; 0 where there is no figure per review."""
    points = entry["review"]["points"]
    if points is None:
        return 0.0
    return min(pool_price.POOL_POINTS, merges_at(entry, when) * points)


def reserve(pool, now, queue_steps, merge_rate, review, job, five_hour=None):
    """One pool's reserve and gate at `now`.

    `pool` is a pool row (state.json's) with its name, used_pct and resets;
    `queue_steps` the steps the queue has left (None if unknown, which leaves
    the merges uncapped) and `merge_rate` the merged steps a day (as
    pool_price's); `review` and `job` are `review_points`' and `job_points`'
    answers; `five_hour` {"pct", "resets"} is the five-hour window, where the
    pool has one and it was read.
    """
    notes = []
    resets = pool.get("resets")
    out = {
        "pool": pool["name"], "now": base.fmt(now), "resets": resets,
        "days_to_reset": None, "used_pct": pool.get("used_pct"),
        "remaining_pct": None, "reserve_pct": None, "free_pct": None,
        "expected_merges": None, "queue_steps": queue_steps,
        "merge_rate": merge_rate, "review": review, "job": job,
        "five_hour": five_hour, "state": CLOSED, "why": None,
        "closed_until": resets or base.fmt(now + UNKNOWN_REOPEN),
        "notes": notes}
    if out["used_pct"] is None or not resets:
        out["why"] = "no reading of the pool"
        return out
    days_left = (base.parse_time(resets) - now) / DAY
    out["days_to_reset"] = max(0.0, days_left)
    out["remaining_pct"] = max(0.0, pool_price.POOL_POINTS - out["used_pct"])
    if days_left <= 0:
        out["why"] = ("the reading is of a window that has ended; read the "
                      "pool again")
        return out
    if queue_steps is None:
        notes.append("the queue could not be read, so the expected merges "
                     "are not capped by it")
    out["expected_merges"] = merges_at(out, now)
    if review["points"] is None:
        notes.append("no reserve is kept: " + review["why"])
    # A pool holds 100 points, so it can keep no more than that.
    out["reserve_pct"] = reserve_at(out, now)
    if job["points"] is None:
        notes.append("a job is taken to cost nothing: " + job["why"])
    out["free_pct"] = max(0.0, out["remaining_pct"] - out["reserve_pct"])
    if out["remaining_pct"] <= 0:
        out["why"] = "the pool is used up"
    elif (five_hour is not None
          and five_hour["pct"] >= FIVE_HOUR_CLOSED_PCT):
        out["why"] = ("the five-hour window is at %s%%, %s%% or more"
                      % (pct_text(five_hour["pct"]),
                         pct_text(FIVE_HOUR_CLOSED_PCT)))
        out["closed_until"] = (five_hour["resets"]
                               or base.fmt(now + UNKNOWN_REOPEN))
    elif out["free_pct"] <= 0:
        out["state"] = REVIEWS_ONLY
        out["why"] = ("nothing is free: the reserve keeps the %s points "
                      "left for deciding reviews"
                      % pct_text(out["remaining_pct"]))
    else:
        out["state"] = OPEN
    return out


def burn_rate(spent, now):
    """The points a day the pool has been spending, or None.

    `spent` is [{"when", "used_pct"}], oldest first (cost_data.spent_points).
    The rate is the rise from the last reading at least RATE_LOOKBACK old
    (else the first) to the last reading, over the time between them: None
    where that is no time, as with one reading or a last reading older than
    the lookback. It never falls below 0.
    """
    if len(spent) < 2:
        return None
    last = spent[-1]
    cutoff = now - RATE_LOOKBACK
    older = [p for p in spent if base.parse_time(p["when"]) <= cutoff]
    first = older[-1] if older else spent[0]
    days = (base.parse_time(last["when"])
            - base.parse_time(first["when"])) / DAY
    if days <= 0:
        return None
    return max(0.0, (last["used_pct"] - first["used_pct"]) / days)


def nearest_second(when):
    """`when` as an ISO time rounded to the nearest second: base.fmt
    truncates (strftime drops the microseconds), and a crossing found by
    interpolation lies a hair under a whole second as often as over it."""
    return base.fmt(when + datetime.timedelta(seconds=0.5))


def forecast(entry, rate, now):
    """Where the pool's remaining points go at `rate` points a day, and the
    first time they fall to the reserve.

    {"rate_pct_per_day", "points", "crosses", "across_now"}: `points` are the
    start (now) and the end, the crossing or else the reset; `crosses` an ISO
    time, or None where the remaining points stay over the reserve to the
    reset (and what is left then lapses unspent). None for a pool with
    nothing left, no reading, or a reading of a window that has ended (no
    reserve is made).
    Found at FORECAST_STEPS equal steps, the crossing inside the step by
    linear interpolation (both curves are straight inside a step but for the
    bend where the queue stops capping the reserve).
    """
    if not entry["remaining_pct"] or entry["reserve_pct"] is None:
        return None
    resets = base.parse_time(entry["resets"])
    left_now = entry["remaining_pct"]

    def left(when):
        return max(0.0, left_now - rate * (when - now) / DAY)

    def gap(when):
        return left(when) - reserve_at(entry, when)

    before, before_gap = now, gap(now)
    crossing = now if before_gap <= 0 else None
    for step in range(1, FORECAST_STEPS + 1):
        if crossing is not None:
            break
        when = now + (resets - now) * step / FORECAST_STEPS
        after_gap = gap(when)
        if after_gap <= 0:
            crossing = before + (when - before) * (
                before_gap / (before_gap - after_gap))
        before, before_gap = when, after_gap
    end = resets if crossing is None else crossing
    return {
        "rate_pct_per_day": rate,
        "points": [{"when": base.fmt(now), "remaining_pct": left_now},
                   {"when": nearest_second(end), "remaining_pct": left(end)}],
        "crosses": None if crossing is None else nearest_second(crossing),
        # Whether it is across the reserve at `now` itself: the strings of
        # `crosses` and the first point are rounded differently and cannot be
        # compared for it.
        "across_now": gap(now) <= 0}


def exit_status(entry):
    return STATE_EXIT[entry["state"]]


def free_at(entry, cost):
    """The time a job of `cost` points stops dipping into the reserve.

    The remaining points less `cost` leave m = spare / points-per-review
    merges to keep a reserve for; the reserve is that low once the merges
    still expected, merge rate x time left, are m. A job dearer than what is
    left waits for the reset. Only a refused job asks, and then the reserve
    is positive, so there is a merge rate and the answer lies between now and
    the reset.
    """
    resets = base.parse_time(entry["resets"])
    spare = entry["remaining_pct"] - cost
    if spare < 0:
        return resets
    days = spare / entry["review"]["points"] / entry["merge_rate"]
    return resets - days * DAY


def gate(entry, deciding):
    """None where a job may start, else {"why", "until"} (an ISO time).

    A closed pool refuses every job until it reopens. Otherwise a deciding
    review is never refused, and any other job is when it would leave less
    than the reserve; that lasts until `free_at`.
    """
    if entry["state"] == CLOSED:
        return {"why": entry["why"], "until": entry["closed_until"]}
    if deciding:
        return None
    cost = entry["job"]["points"] or 0.0
    left = entry["remaining_pct"] - cost
    if left >= entry["reserve_pct"]:
        return None
    return {
        "why": ("a job of about %s points would leave %s of the %s points "
                "reserved for deciding reviews until the reset"
                % (pct_text(cost), pct_text(max(0.0, left)),
                   pct_text(entry["reserve_pct"]))),
        "until": base.fmt(free_at(entry, cost))}


def render_text(entry):
    """The reserve as the command prints it."""
    lines = ["%s: %s" % (entry["pool"], entry["state"])]
    # No reserve is made for a pool with no reading or whose reading is of a
    # window that has ended.
    if entry["reserve_pct"] is None:
        return "\n".join(lines + ["  " + entry["why"]]) + "\n"
    review = entry["review"]
    lines += [
        "  %-9s  %s%%" % ("remaining", pct_text(entry["remaining_pct"])),
        "  %-9s  %s%%  for deciding reviews until the reset: %.1f expected "
        "merges x %s points per review" % (
            "reserve", pct_text(entry["reserve_pct"]),
            entry["expected_merges"] or 0.0,
            "?" if review["points"] is None else pct_text(review["points"])),
        "  %-9s  %s%%" % ("free", pct_text(entry["free_pct"])),
        "  resets %s in %.1f days" % (entry["resets"],
                                      entry["days_to_reset"]),
        "  per review: " + review["why"],
        "  per job: " + entry["job"]["why"]]
    if entry["why"]:
        lines.append("  " + entry["why"])
    return "\n".join(lines + ["  note: " + n for n in entry["notes"]]) + "\n"
