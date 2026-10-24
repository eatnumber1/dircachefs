# SPDX-License-Identifier: MIT
"""What a perishable pool keeps for deciding reviews until its reset.

    cost_model.py reserve POOL [--days N] [--state FILE] [--json]

A weekly pool that resets unspent is lost, so it is spent fully and in
bursts: an even pace is not the target. What must never happen is running
out of what only that pool can do. The deciding reviewer is of another family
than the author, so Claude-written code needs Kimi or DeepSeek on the Go plan,
and with Go gone merges block or fall back to a Claude pool that is over pace
(russ and the orchestrator, 2026-10-24, when the Go week went from 6% to 100%
in under eight hours). So the pool keeps a reserve:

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
# the orchestrator, 2026-10-24, the 25.128 brief: "0 = may spend, 10 = only
# deciding reviews, 11 = nothing"). 10 is also what go-feeder's drive.sh
# exits on a usage limit, so it reads the same there.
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
# 2026-10-24: the claude-haiku-5-5 worker of 25.119 (726,150 tokens, ledger
# row of 15:06:05Z) with the meter at 62.1% at 15:03:05Z and 63.5% at
# 15:06:07Z, the only Go work in those minutes.
DEFAULT_JOB_POINTS = 1.4
DEFAULT_POINTS = {
    GO_POOL: {"review": DEFAULT_REVIEW_POINTS,
                          "job": DEFAULT_JOB_POINTS}}
# The five-hour window is full enough to refuse every job at this percent
# (russ and the orchestrator, 2026-10-24, the 25.128 brief: "refuse when it's
# at 95% or more").
FIVE_HOUR_CLOSED_PCT = 95.0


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
        "closed_until": resets, "notes": notes}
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
    merges = merge_rate * days_left
    if queue_steps is not None:
        merges = min(queue_steps, merges)
    out["expected_merges"] = merges
    if review["points"] is None:
        notes.append("no reserve is kept: " + review["why"])
        out["reserve_pct"] = 0.0
    else:
        # A pool holds 100 points, so it can keep no more than that.
        out["reserve_pct"] = min(pool_price.POOL_POINTS,
                                 merges * review["points"])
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
        out["closed_until"] = five_hour["resets"]
    elif out["free_pct"] <= 0:
        out["state"] = REVIEWS_ONLY
        out["why"] = ("nothing is free: the reserve keeps the %s points "
                      "left for deciding reviews"
                      % pct_text(out["remaining_pct"]))
    else:
        out["state"] = OPEN
    return out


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
    if entry["remaining_pct"] is None:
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
