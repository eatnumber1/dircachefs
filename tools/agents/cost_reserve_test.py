# SPDX-License-Identifier: MIT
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
        for name in ("dispatch-ledger.tsv", "review-findings.tsv"):
            shutil.copy(os.path.join(TESTDATA, "cost_model", name), plan)
        shutil.copy(os.path.join(TESTDATA, "pool_price", "README.md"), plan)
        shutil.copytree(os.path.join(TESTDATA, "cost_model", "runs"),
                        os.path.join(self.home, ".cache", "dcfs",
                                     "foreman-runs"))
        self.dash = os.path.join(self.home, "dash")
        os.makedirs(self.dash)
        for name in ("budget.json", "pools_history.json"):
            shutil.copy(os.path.join(TESTDATA, "cost_model", name), self.dash)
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
