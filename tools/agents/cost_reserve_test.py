# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests for cost_reserve: the points a perishable pool keeps for reviews.

Every figure is worked out by hand from one pool read at 2026-10-24T00:00Z:
it resets two days later (2026-10-26T00:00Z), the queue holds 10 steps and
2 merge each day, so 4 merges are expected before the reset. At 5 points per
deciding review the reserve is 4 x 5 = 20 points.
"""

import datetime
import io
import json
import os
import shutil
import tempfile
import unittest

import cost_data
import cost_model
import cost_reserve
import dashboard_base as base
import opencode_go

UTC = datetime.timezone.utc
NOW = datetime.datetime(2026, 10, 24, tzinfo=UTC)
RESETS = "2026-10-26T00:00:00Z"
TESTDATA = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                        "testdata")
GO_WEEK = "OpenCode Go week"
REVIEW = {"points": 5.0, "measured": 4, "source": "measured",
          "why": "mean of 4 measured reviews on OpenCode Go week"}
JOB = {"points": 1.0, "measured": 4, "source": "measured",
       "why": "mean of 4 measured jobs on OpenCode Go week"}


def pool(used_pct=70.0, resets=RESETS, name=GO_WEEK):
    return {"name": name, "kind": "weekly", "used_pct": used_pct,
            "resets": resets, "window_start": "2026-10-19T00:00:00Z"}


def reserve_of(used_pct=70.0, queue_steps=10, merge_rate=2.0, review=REVIEW,
               job=JOB, five_hour=None, **kwargs):
    return cost_reserve.reserve(
        pool(used_pct, **kwargs), NOW, queue_steps, merge_rate, review, job,
        five_hour)


class Figure:
    """The parts of a cost_data.Job the reserve reads."""

    def __init__(self, pool_name, role, pct):
        self.pool, self.role, self.pct = pool_name, role, pct


class PointsTest(unittest.TestCase):

    def test_three_measured_reviews_give_their_mean(self):
        jobs = [Figure(GO_WEEK, "review", p) for p in (2.0, 4.0, 9.0)]
        got = cost_reserve.review_points(jobs, GO_WEEK)
        self.assertEqual(got["source"], "measured")
        self.assertEqual(got["measured"], 3)
        self.assertAlmostEqual(got["points"], 5.0)

    def test_fewer_than_three_use_the_default_and_say_so(self):
        jobs = [Figure(GO_WEEK, "review", 2.0), Figure(GO_WEEK, "review", 4.0)]
        got = cost_reserve.review_points(jobs, GO_WEEK)
        self.assertEqual(got["source"], "default")
        self.assertEqual(got["measured"], 2)
        self.assertEqual(got["points"], cost_reserve.DEFAULT_REVIEW_POINTS)
        self.assertIn("2 of 3", got["why"])

    def test_only_this_pools_measured_review_rows_count(self):
        jobs = [Figure(GO_WEEK, "review", 2.0)] * 2
        jobs += [Figure("Claude week", "review", 2.0),
                 Figure(GO_WEEK, "worker", 2.0),
                 Figure(GO_WEEK, "review", None)]
        got = cost_reserve.review_points(jobs, GO_WEEK)
        self.assertEqual((got["source"], got["measured"]), ("default", 2))

    def test_a_job_is_any_measured_session_that_is_not_a_review(self):
        jobs = [Figure(GO_WEEK, "worker", p) for p in (1.0, 2.0)]
        jobs += [Figure(GO_WEEK, "survey", 3.0),
                 Figure(GO_WEEK, "review", 90.0)]
        got = cost_reserve.job_points(jobs, GO_WEEK)
        self.assertEqual(got["source"], "measured")
        self.assertAlmostEqual(got["points"], 2.0)

    def test_a_pool_with_no_default_has_no_points(self):
        got = cost_reserve.review_points([], "Claude week")
        self.assertEqual((got["source"], got["points"]), ("none", None))
        self.assertIn("no default", got["why"])


class ReserveTest(unittest.TestCase):

    def test_the_reserve_is_expected_merges_times_points_per_review(self):
        got = reserve_of(used_pct=70.0)
        self.assertAlmostEqual(got["days_to_reset"], 2.0)
        self.assertAlmostEqual(got["expected_merges"], 4.0)
        self.assertAlmostEqual(got["remaining_pct"], 30.0)
        self.assertAlmostEqual(got["reserve_pct"], 20.0)
        self.assertAlmostEqual(got["free_pct"], 10.0)
        self.assertEqual(got["state"], cost_reserve.OPEN)

    def test_the_queue_caps_the_expected_merges(self):
        got = reserve_of(queue_steps=3)
        self.assertAlmostEqual(got["expected_merges"], 3.0)
        self.assertAlmostEqual(got["reserve_pct"], 15.0)

    def test_an_unknown_queue_does_not_cap_and_says_so(self):
        got = reserve_of(queue_steps=None)
        self.assertAlmostEqual(got["expected_merges"], 4.0)
        self.assertTrue(any("queue" in n for n in got["notes"]))

    def test_no_merge_rate_keeps_nothing(self):
        got = reserve_of(merge_rate=0.0)
        self.assertEqual(got["reserve_pct"], 0.0)
        self.assertEqual(got["state"], cost_reserve.OPEN)

    def test_the_reserve_is_never_more_than_the_pool_holds(self):
        got = reserve_of(queue_steps=1000, merge_rate=100.0)
        self.assertEqual(got["reserve_pct"], 100.0)
        self.assertEqual(got["free_pct"], 0.0)

    def test_nothing_free_leaves_reviews_only(self):
        got = reserve_of(used_pct=80.0)
        self.assertAlmostEqual(got["remaining_pct"], 20.0)
        self.assertEqual(got["free_pct"], 0.0)
        self.assertEqual(got["state"], cost_reserve.REVIEWS_ONLY)

    def test_a_used_up_pool_is_closed(self):
        got = reserve_of(used_pct=100.0)
        self.assertEqual(got["state"], cost_reserve.CLOSED)
        self.assertIn("used up", got["why"])

    def test_a_reading_of_a_window_that_has_ended_is_closed(self):
        got = reserve_of(resets="2026-10-23T00:00:00Z")
        self.assertEqual(got["state"], cost_reserve.CLOSED)
        self.assertIn("ended", got["why"])

    def test_a_pool_with_no_reading_is_closed(self):
        got = reserve_of(used_pct=None)
        self.assertEqual(got["state"], cost_reserve.CLOSED)
        self.assertIn("no reading", got["why"])

    def test_a_pool_with_no_review_figure_keeps_nothing_and_says_so(self):
        none = {"points": None, "measured": 0, "source": "none",
                "why": "no default for this pool"}
        got = reserve_of(review=none)
        self.assertEqual(got["reserve_pct"], 0.0)
        self.assertTrue(any("no default" in n for n in got["notes"]))

    def test_the_five_hour_window_at_95_percent_closes_the_gate(self):
        five = {"pct": 95.0, "resets": "2026-10-24T03:00:00Z"}
        got = reserve_of(five_hour=five)
        self.assertEqual(got["state"], cost_reserve.CLOSED)
        self.assertIn("five-hour", got["why"])
        self.assertEqual(got["closed_until"], "2026-10-24T03:00:00Z")

    def test_a_five_hour_window_with_no_reset_time_holds_for_five_hours(self):
        five = {"pct": 96.0, "resets": None}
        got = reserve_of(five_hour=five)
        self.assertEqual(got["closed_until"], "2026-10-24T05:00:00Z")
        self.assertEqual(cost_reserve.gate(got, True)["until"],
                         "2026-10-24T05:00:00Z")

    def test_a_pool_with_no_reading_or_reset_holds_for_five_hours(self):
        got = cost_reserve.reserve(
            {"name": GO_WEEK, "used_pct": None}, NOW, 10, 2.0, REVIEW, JOB)
        self.assertEqual(got["closed_until"], "2026-10-24T05:00:00Z")
        self.assertEqual(cost_reserve.gate(got, False)["until"],
                         "2026-10-24T05:00:00Z")

    def test_the_five_hour_window_just_under_95_percent_does_not(self):
        five = {"pct": 94.9, "resets": "2026-10-24T03:00:00Z"}
        self.assertEqual(reserve_of(five_hour=five)["state"],
                         cost_reserve.OPEN)

    def test_the_exit_status_follows_the_state(self):
        self.assertEqual(cost_reserve.exit_status(reserve_of(70.0)), 0)
        self.assertEqual(cost_reserve.exit_status(reserve_of(80.0)), 10)
        self.assertEqual(cost_reserve.exit_status(reserve_of(100.0)), 11)


class GateTest(unittest.TestCase):

    def test_a_job_that_would_dip_into_the_reserve_is_refused(self):
        refused = cost_reserve.gate(reserve_of(used_pct=80.0), False)
        self.assertIn("reserve", refused["why"])

    def test_a_job_that_leaves_exactly_the_reserve_is_allowed(self):
        # 30 left, 1 point job, reserve 20: 29 >= 20.
        self.assertIsNone(cost_reserve.gate(reserve_of(70.0), False))
        # 21 left, 1 point job: 20 >= 20.
        self.assertIsNone(cost_reserve.gate(reserve_of(79.0), False))
        # 20 left: 19 < 20.
        self.assertIsNotNone(cost_reserve.gate(reserve_of(80.0), False))

    def test_a_deciding_review_is_never_refused_while_the_pool_has_any(self):
        self.assertIsNone(cost_reserve.gate(reserve_of(99.9), True))
        self.assertIsNone(cost_reserve.gate(reserve_of(80.0), True))

    def test_a_used_up_pool_refuses_even_a_deciding_review(self):
        refused = cost_reserve.gate(reserve_of(100.0), True)
        self.assertIn("used up", refused["why"])
        self.assertEqual(refused["until"], RESETS)

    def test_a_refusal_lasts_until_the_reserve_frees_the_job_up(self):
        # 20 left, 1 point job: 19 / 5 = 3.8 merges may still be expected,
        # which is 3.8 / 2 = 1.9 days before the reset: 02:24 on 10-24.
        refused = cost_reserve.gate(reserve_of(80.0), False)
        self.assertEqual(refused["until"], "2026-10-24T02:24:00Z")

    def test_a_job_dearer_than_what_is_left_waits_for_the_reset(self):
        big = dict(JOB, points=25.0)
        entry = reserve_of(80.0, job=big)
        self.assertEqual(cost_reserve.gate(entry, False)["until"], RESETS)

    def test_a_queue_that_is_short_of_the_merges_needed_frees_it_at_once(self):
        # The queue is 3 steps: reserve 15; 20 - 1 >= 15, nothing to refuse.
        self.assertIsNone(cost_reserve.gate(reserve_of(80.0, queue_steps=3),
                                            False))

    def test_a_five_hour_window_refuses_every_job_until_it_resets(self):
        five = {"pct": 96.0, "resets": "2026-10-24T03:00:00Z"}
        entry = reserve_of(five_hour=five)
        for deciding in (False, True):
            refused = cost_reserve.gate(entry, deciding)
            self.assertEqual(refused["until"], "2026-10-24T03:00:00Z")
            self.assertIn("five-hour", refused["why"])

    def test_a_pool_with_no_job_figure_lets_a_job_cost_nothing(self):
        none = {"points": None, "measured": 0, "source": "none", "why": "x"}
        entry = reserve_of(80.0, job=none)
        self.assertIsNone(cost_reserve.gate(entry, False))
        self.assertTrue(any("job" in n for n in entry["notes"]))

    def test_the_entry_survives_a_trip_through_json(self):
        entry = json.loads(json.dumps(reserve_of(80.0)))
        self.assertIsNotNone(cost_reserve.gate(entry, False))


class TextTest(unittest.TestCase):

    def test_the_text_gives_remaining_reserve_free_and_the_reset(self):
        text = cost_reserve.render_text(reserve_of(70.0))
        for want in ("remaining  30%", "reserve    20%", "free       10%",
                     "resets 2026-10-26T00:00:00Z", "open"):
            self.assertIn(want, text)
        self.assertIn("4.0 expected merges x 5 points", text)

    def test_the_default_is_said_in_the_text(self):
        default = dict(REVIEW, source="default", measured=1,
                       why="1 of 3 reviews measured; default 7.2")
        text = cost_reserve.render_text(reserve_of(70.0, review=default))
        self.assertIn("1 of 3 reviews measured", text)


def spent(*points):
    """pool-row readings from (hours before NOW, used percent)."""
    return [{"when": base.fmt(NOW - datetime.timedelta(hours=h)),
             "used_pct": used} for h, used in points]


class ReserveAtTest(unittest.TestCase):
    """The reserve over time: it falls to 0 at the reset."""

    def test_it_falls_by_the_merges_expected_in_the_time_that_is_gone(self):
        entry = reserve_of(70.0)
        day = datetime.timedelta(days=1)
        self.assertAlmostEqual(cost_reserve.reserve_at(entry, NOW), 20.0)
        self.assertAlmostEqual(cost_reserve.reserve_at(entry, NOW + day), 10.0)
        self.assertEqual(cost_reserve.reserve_at(
            entry, NOW + 2 * day), 0.0)

    def test_it_is_nothing_after_the_reset(self):
        entry = reserve_of(70.0)
        late = NOW + datetime.timedelta(days=3)
        self.assertEqual(cost_reserve.reserve_at(entry, late), 0.0)

    def test_the_queue_caps_it_until_the_merges_left_fall_under_the_queue(self):
        entry = reserve_of(70.0, queue_steps=3)
        day = datetime.timedelta(days=1)
        self.assertAlmostEqual(cost_reserve.reserve_at(entry, NOW), 15.0)
        self.assertAlmostEqual(cost_reserve.reserve_at(entry, NOW + day), 10.0)

    def test_a_pool_with_no_review_figure_keeps_nothing_at_any_time(self):
        none = {"points": None, "measured": 0, "source": "none", "why": "x"}
        entry = reserve_of(70.0, review=none)
        self.assertEqual(cost_reserve.reserve_at(entry, NOW), 0.0)

    def test_it_agrees_with_the_reserve_made_at_that_time(self):
        later = NOW + datetime.timedelta(hours=12)
        entry = cost_reserve.reserve(pool(70.0), later, 10, 2.0, REVIEW, JOB)
        self.assertAlmostEqual(
            cost_reserve.reserve_at(reserve_of(70.0), later),
            entry["reserve_pct"])


class BurnRateTest(unittest.TestCase):
    """The spend rate: points a day over the last six hours."""

    def test_it_is_the_rise_since_the_reading_six_hours_ago(self):
        rate = cost_reserve.burn_rate(spent((12, 50), (6, 58), (0, 70)), NOW)
        self.assertAlmostEqual(rate, (70 - 58) / 0.25)

    def test_the_reading_before_the_lookback_is_the_baseline(self):
        # No reading at six hours: the last one before it, 72 hours ago.
        rate = cost_reserve.burn_rate(spent((72, 0), (2, 65), (0, 70)), NOW)
        self.assertAlmostEqual(rate, 70 / 3)

    def test_a_window_younger_than_the_lookback_starts_at_its_first_reading(
            self):
        rate = cost_reserve.burn_rate(spent((2, 65), (0, 70)), NOW)
        self.assertAlmostEqual(rate, 5 / (2 / 24))

    def test_one_reading_is_no_rate(self):
        self.assertIsNone(cost_reserve.burn_rate(spent((0, 70)), NOW))
        self.assertIsNone(cost_reserve.burn_rate([], NOW))

    def test_a_last_reading_older_than_the_lookback_is_its_own_baseline(self):
        # The rate is taken over the readings, not up to now: with the last
        # one 26 hours old there is no interval.
        self.assertIsNone(cost_reserve.burn_rate(
            spent((50, 5), (26, 7)), NOW))

    def test_a_rate_never_falls_below_zero(self):
        rate = cost_reserve.burn_rate(spent((8, 72), (0, 70)), NOW)
        self.assertEqual(rate, 0.0)


class ForecastTest(unittest.TestCase):
    """Where the remaining points would go at a spend rate, and where they
    cross the reserve. The reserve falls 10 points a day from 20 (4 merges x
    5 points over 2 days); 30 points remain."""

    def forecast(self, rate, used_pct=70.0):
        return cost_reserve.forecast(reserve_of(used_pct), rate, NOW)

    def test_a_rate_over_the_reserves_fall_crosses_it(self):
        # 30 - 20x = 20 - 10x at x = 1 day, where 10 points are left.
        got = self.forecast(20.0)
        self.assertEqual(got["crosses"], "2026-10-25T00:00:00Z")
        self.assertEqual(got["points"][0], {"when": "2026-10-24T00:00:00Z",
                                            "remaining_pct": 30.0})
        self.assertEqual(got["points"][-1]["when"], "2026-10-25T00:00:00Z")
        self.assertAlmostEqual(got["points"][-1]["remaining_pct"], 10.0)
        self.assertEqual(got["rate_pct_per_day"], 20.0)

    def test_across_now_does_not_depend_on_the_clock_having_a_fraction(self):
        # With microseconds in `now` the rounded crossing and the truncated
        # first point are different strings; across_now is still true.
        now = NOW + datetime.timedelta(microseconds=700000)
        got = cost_reserve.forecast(reserve_of(85.0), 1.0, now)
        self.assertTrue(got["across_now"])
        self.assertNotEqual(got["crosses"], got["points"][0]["when"])

    def test_a_pool_with_something_free_is_not_across_now(self):
        self.assertFalse(self.forecast(20.0)["across_now"])

    def test_a_rate_under_the_reserves_fall_never_does(self):
        # 5 points a day: 20 are left at the reset, and lost.
        got = self.forecast(5.0)
        self.assertIsNone(got["crosses"])
        self.assertEqual(got["points"][-1], {"when": RESETS,
                                             "remaining_pct": 20.0})

    def test_no_spending_keeps_what_is_left_to_the_reset(self):
        got = self.forecast(0.0)
        self.assertIsNone(got["crosses"])
        self.assertEqual(got["points"][-1], {"when": RESETS,
                                             "remaining_pct": 30.0})

    def test_a_pool_with_nothing_free_is_across_the_reserve_now(self):
        got = self.forecast(1.0, used_pct=80.0)
        self.assertEqual(got["crosses"], "2026-10-24T00:00:00Z")
        self.assertTrue(got["across_now"])
        self.assertEqual(len(got["points"]), 2)

    def test_the_queue_cap_bends_the_reserve_and_the_crossing_follows(self):
        # Queue 3: the reserve is 15 until 1.5 days are left (x = 0.5), then
        # falls 10 a day. 30 - 20x = 15 would be x = 0.75, after the bend, so
        # it is 30 - 20x = 20 - 10x again: x = 1 day.
        entry = reserve_of(70.0, queue_steps=3)
        got = cost_reserve.forecast(entry, 20.0, NOW)
        self.assertEqual(got["crosses"], "2026-10-25T00:00:00Z")

    def test_a_crossing_between_two_samples_is_found_between_them(self):
        # 30 - 40x = 20 - 10x at x = 1/3 day: 8 hours on.
        got = self.forecast(40.0)
        self.assertEqual(got["crosses"], "2026-10-24T08:00:00Z")

    def test_a_pool_that_has_no_reading_has_no_forecast(self):
        self.assertIsNone(cost_reserve.forecast(
            reserve_of(used_pct=None), 5.0, NOW))

    def test_a_reading_of_a_window_that_has_ended_has_no_forecast(self):
        self.assertIsNone(cost_reserve.forecast(
            reserve_of(resets="2026-10-23T00:00:00Z"), 5.0, NOW))

    def test_a_used_up_pool_has_no_forecast(self):
        self.assertIsNone(cost_reserve.forecast(
            reserve_of(used_pct=100.0), 5.0, NOW))


def go_status(week_pct=50.0, five_pct=10.0):
    def window(name, pct, resets):
        return opencode_go.Window(
            name, int(pct * 1000), 100000, None, resets)
    week_resets = datetime.datetime(2026, 10, 26, tzinfo=UTC)
    five_resets = datetime.datetime(2026, 10, 24, 3, tzinfo=UTC)
    return opencode_go.GoStatus({
        "fiveHour": window("fiveHour", five_pct, five_resets),
        "week": window("week", week_pct, week_resets),
        "month": window("month", 1.0, week_resets)})


class ReserveCommandTest(unittest.TestCase):
    """`cost_model.py reserve`, over the pool_price fixture.

    Its README queues 5 steps and the fixture ledger merged 2 in the week, so
    the merge rate is 2/7 a day; the Go week resets in 2 days.
    """

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.home = tmp.name
        self.root = os.path.join(tmp.name, "repo")
        plan = os.path.join(self.root, "docs", "plan")
        os.makedirs(plan)
        shutil.copytree(os.path.join(TESTDATA, "cost_model",
                                     "review-findings"),
                        os.path.join(plan, "review-findings"))
        shutil.copy(os.path.join(TESTDATA, "pool_price", "README.md"), plan)
        shutil.copytree(os.path.join(TESTDATA, "cost_model", "runs"),
                        os.path.join(self.home, ".cache", "dcfs",
                                     "foreman-runs"))
        self.dash = os.path.join(self.home, "dash")
        os.makedirs(self.dash)
        for name in ("budget.json", "pools_history.json"):
            shutil.copy(os.path.join(TESTDATA, "cost_model", name), self.dash)
        shutil.copy(os.path.join(TESTDATA, "cost_model",
                                 "dispatch-ledger.tsv"),
                    os.path.join(self.dash, "dispatch_ledger.tsv"))
        shutil.copy(os.path.join(TESTDATA, "pool_price", "state.json"),
                    self.dash)
        self.environ = {"HOME": self.home, "DCFS_DASHBOARD_DIR": self.dash}

    def run_main(self, pool_name, *argv, status=None):
        out, err = io.StringIO(), io.StringIO()
        meter = status if status is not None else go_status()
        code = cost_model.main(
            ["reserve", pool_name, "--root", self.root, *argv], stdout=out,
            stderr=err, environ=self.environ, clock=lambda: NOW,
            go_meter=lambda: meter)
        return code, out.getvalue(), err.getvalue()

    def set_used(self, name, used):
        path = os.path.join(self.dash, "state.json")
        with open(path, encoding="utf-8") as f:
            state = json.load(f)
        next(p for p in state["pools"] if p["name"] == name)["used_pct"] = used
        with open(path, "w", encoding="utf-8") as f:
            json.dump(state, f)

    def test_the_go_week_is_read_from_the_meter_not_the_state(self):
        # The state says 10% used; the meter 50%.
        code, out, err = self.run_main(GO_WEEK, "--json")
        self.assertEqual((code, err), (0, ""))
        got = json.loads(out)
        self.assertAlmostEqual(got["remaining_pct"], 50.0)
        self.assertEqual(got["resets"], RESETS)
        self.assertEqual(got["state"], "open")

    def test_the_default_for_a_pool_with_no_review_rows_is_said(self):
        _, out, _ = self.run_main(GO_WEEK, "--json")
        review = json.loads(out)["review"]
        self.assertEqual(review["source"], "default")
        self.assertEqual(review["points"], cost_reserve.DEFAULT_REVIEW_POINTS)
        self.assertIn("default", self.run_main(GO_WEEK)[1])

    def test_the_exit_status_says_what_may_be_spent(self):
        # 2/7 merges a day x 2 days = 0.57 merges x 7.2 points = 4.1 points.
        self.assertEqual(self.run_main(GO_WEEK, status=go_status(90.0))[0], 0)
        self.assertEqual(self.run_main(GO_WEEK, status=go_status(97.0))[0], 10)
        self.assertEqual(self.run_main(GO_WEEK, status=go_status(100.0))[0],
                         11)

    def test_a_five_hour_window_nearly_full_exits_11(self):
        code, out, _ = self.run_main(
            GO_WEEK, "--json", status=go_status(10.0, five_pct=96.0))
        self.assertEqual(code, 11)
        self.assertEqual(json.loads(out)["closed_until"],
                         "2026-10-24T03:00:00Z")

    def test_another_pool_is_read_from_the_dashboards_state(self):
        self.set_used("Claude week", 99.0)
        code, out, _ = self.run_main("Claude week", "--json")
        got = json.loads(out)
        self.assertAlmostEqual(got["remaining_pct"], 1.0)
        self.assertEqual(got["review"]["source"], "none")
        self.assertEqual(code, 0)

    def test_a_pool_with_no_reading_is_closed_and_says_why(self):
        self.set_used("Claude week", None)
        code, out, _ = self.run_main("Claude week")
        self.assertEqual(code, 11)
        self.assertIn("closed", out)
        self.assertIn("no reading of the pool", out)

    def test_a_pool_missing_from_the_state_is_a_usage_error(self):
        path = os.path.join(self.dash, "state.json")
        with open(path, encoding="utf-8") as f:
            state = json.load(f)
        state["pools"] = [p for p in state["pools"]
                          if p["name"] != "Claude week"]
        with open(path, "w", encoding="utf-8") as f:
            json.dump(state, f)
        code, _, err = self.run_main("Claude week")
        self.assertEqual(code, 2)
        self.assertIn("Claude week", err)

    def test_a_reading_of_a_window_that_has_ended_prints_why_and_exits_11(
            self):
        path = os.path.join(self.dash, "state.json")
        with open(path, encoding="utf-8") as f:
            state = json.load(f)
        next(p for p in state["pools"] if p["name"] == "Claude week")[
            "resets"] = "2026-10-23T00:00:00Z"
        with open(path, "w", encoding="utf-8") as f:
            json.dump(state, f)
        code, out, err = self.run_main("Claude week")
        self.assertEqual((code, err), (11, ""))
        self.assertIn("closed", out)
        self.assertIn("window that has ended", out)

    def test_a_five_hour_window_with_no_reset_time_still_closes_the_gate(
            self):
        def window(name, pct, resets):
            return opencode_go.Window(name, int(pct * 1000), 100000, None,
                                      resets)
        week = datetime.datetime(2026, 10, 26, tzinfo=UTC)
        status = opencode_go.GoStatus({
            "fiveHour": window("fiveHour", 96.0, None),
            "week": window("week", 10.0, week),
            "month": window("month", 1.0, week)})
        code, out, _ = self.run_main(GO_WEEK, "--json", status=status)
        self.assertEqual(code, 11)
        self.assertEqual(json.loads(out)["closed_until"],
                         "2026-10-24T05:00:00Z")

    def test_a_meter_that_cannot_be_read_is_a_usage_error(self):
        def broken():
            raise opencode_go.GoMeterError("HTTP 500")
        out, err = io.StringIO(), io.StringIO()
        code = cost_model.main(
            ["reserve", GO_WEEK, "--root", self.root], stdout=out,
            stderr=err, environ=self.environ, clock=lambda: NOW,
            go_meter=broken)
        self.assertEqual(code, 2)
        self.assertIn("HTTP 500", err.getvalue())
        self.assertEqual(out.getvalue(), "")

    def test_a_pool_the_state_does_not_have_is_a_usage_error(self):
        code, out, err = self.run_main("Nonesuch week")
        self.assertEqual(code, 2)
        self.assertIn("Nonesuch week", err)
        self.assertIn(GO_WEEK, err)

    def test_a_pool_that_is_not_weekly_is_a_usage_error(self):
        code, _, err = self.run_main("Claude session")
        self.assertEqual(code, 2)
        self.assertIn("weekly", err)

    def test_the_readme_can_be_missing_and_the_reserve_is_still_made(self):
        os.remove(os.path.join(self.root, "docs", "plan", "README.md"))
        code, out, _ = self.run_main(GO_WEEK, "--json")
        self.assertEqual(code, 0)
        self.assertTrue(any("queue" in n for n in json.loads(out)["notes"]))


class DecidingReviewRowTest(unittest.TestCase):
    """A ledger row of a read-only foreman run whose note says it was a
    deciding review is a review, where it would be a survey."""

    def row(self, notes):
        return {
            "id": "r1", "dispatched": "2026-10-23T12:00:00Z",
            "step": "review-25.1", "task_class": "", "agent": "opencode",
            "model": "opencode-go/kimi-k3", "effort": "", "tokens": "1000",
            "duration_s": "5", "rounds": "0", "verdict": "", "notes": notes,
            "input_tokens": "", "output_tokens": "", "cache_read_tokens": "",
            "cache_creation_tokens": ""}

    def roles(self, notes):
        jobs = cost_data.jobs_of([self.row(notes)], {}, [])
        return [j.role for j in jobs]

    def test_a_read_only_run_is_a_survey_by_default(self):
        self.assertEqual(self.roles("foreman mode=read-only; parent=25.1"),
                         ["survey"])

    def test_a_deciding_review_note_makes_it_a_review(self):
        self.assertEqual(
            self.roles("foreman mode=read-only; deciding-review; parent=25.1"),
            ["review"])

    def test_the_jobs_of_the_last_week_are_converted_to_points(self):
        ledger = [self.row("foreman mode=read-only; deciding-review")]
        readings = {cost_data.quota_share.GO_WEEK: (
            "2026-10-26T00:00:00Z",
            [{"when": "2026-10-23T13:00:00Z", "actual": 8.0}])}
        jobs = cost_data.recent_jobs(
            ledger, {}, readings, NOW, 7, [])
        self.assertEqual([(j.role, round(j.pct, 6)) for j in jobs],
                         [("review", 8.0)])
        self.assertEqual(
            cost_data.recent_jobs(ledger, {}, readings, NOW, 0.01, []), [])


if __name__ == "__main__":
    unittest.main()
