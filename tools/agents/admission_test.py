# SPDX-License-Identifier: MIT
"""Tests for admission: whether a foreman job may start now, from a pool's
pace target, its burn over the last six hours and the jobs already running."""

import datetime
import io
import json
import os
import pathlib
import tempfile
import unittest
from unittest import mock

import admission

NOW = datetime.datetime(2026, 11, 4, 12, 0, 0, tzinfo=datetime.timezone.utc)
RESETS = "2026-11-06T12:00:00Z"  # 48 hours after NOW.


def setUpModule():
    """An empty foreman runs directory, so that no test measures a job's
    cost from the real ~/.cache/dcfs/foreman-runs, and an isolated ledger.

    Legacy CLI fixtures explicitly supply zero whole-job cost for their fake
    jobs; their rate-estimation and pace assertions remain unchanged. Real
    nonzero charges and missing-envelope refusal have a dedicated suite.
    """
    global RUNS
    RUNS = tempfile.TemporaryDirectory()
    patcher = mock.patch.object(admission, "DEFAULT_RUNS", RUNS.name)
    patcher.start()
    unittest.addModuleCleanup(patcher.stop)
    ledger = mock.patch.object(admission, "DEFAULT_RESERVATIONS",
                               os.path.join(RUNS.name, "reservations.json"))
    ledger.start()
    unittest.addModuleCleanup(ledger.stop)
    unittest.addModuleCleanup(RUNS.cleanup)


def reading(pool, hours_ago, used, resets=RESETS):
    when = NOW - datetime.timedelta(hours=hours_ago)
    return {"pool": pool, "when": when.strftime("%Y-%m-%dT%H:%M:%SZ"),
            "used_pct": used, "resets": resets}


def weekly(name="Claude week", **extra):
    pool = {"name": name, "kind": "weekly", "target": 95}
    pool.update(extra)
    return pool


class BudgetTest(unittest.TestCase):

    def test_the_budget_rate_is_what_is_left_to_the_target_per_hour(self):
        # (95 - 47) / 48 hours = 1 point an hour.
        rate = admission.budget_rate(47.0, 95, RESETS, NOW)

        self.assertAlmostEqual(rate, 1.0)

    def test_the_reserve_shrinks_the_target_over_the_week(self):
        pool = {"target": 99, "reserve": 10}
        resets = "2026-11-06T12:00:00Z"
        # A full week left: 99 - 10. Half left: 99 - 5. At the reset: 99.
        for left, want in ((168, 89.0), (84, 94.0), (0, 99.0), (500, 89.0)):
            now = admission.parse_time(resets) - datetime.timedelta(
                hours=left)
            self.assertAlmostEqual(
                admission.pool_target(pool, resets, now), want)

    def test_a_pool_without_a_reserve_keeps_its_target(self):
        self.assertEqual(admission.pool_target(
            {"target": 95}, RESETS, NOW), 95)
        self.assertEqual(admission.pool_target({}, RESETS, NOW),
                         admission.DEFAULT_TARGET)

    def test_a_reserve_does_not_turn_the_budget_rate_into_a_refusal(self):
        # 24 hours to the reset: target 99 - 10 * 24 / 168 = 97.571; used 47;
        # budget (97.571 - 47) / 24.
        pool = weekly(target=99, reserve=10)
        history = [reading("Claude week", 1, 47.0, "2026-11-05T12:00:00Z"),
                   reading("Claude week", 0, 47.0, "2026-11-05T12:00:00Z")]
        want = (99 - 10 * 24 / 168.0 - 47.0) / 24.0

        decision = admission.admit(
            pool, history, {"priority": 3, "cost_rate": want + 0.05}, [], [],
            NOW)

        self.assertTrue(decision.admitted)

    def test_a_pool_past_its_target_has_no_budget(self):
        self.assertEqual(admission.budget_rate(96.0, 95, RESETS, NOW), 0.0)

    def test_the_burn_is_the_rise_over_the_last_six_hours(self):
        history = [reading("Claude week", 8, 10.0),
                   reading("Claude week", 6, 30.0),
                   reading("Claude week", 3, 36.0),
                   reading("Claude week", 0, 42.0)]

        burn = admission.burn_rate(history, "Claude week", NOW)

        # From the reading six hours before NOW (30) to NOW (42): 2 an hour;
        # the reading of eight hours ago is outside the window.
        self.assertAlmostEqual(burn, 2.0)

    def test_the_meters_whole_point_does_not_flip_the_burn(self):
        # The meter moves in whole points, about one an hour, so a window of
        # an hour reads 0 or 2 where the truth is 1. Six hours reads 1.0 or
        # 1.17, close enough for a budget of 1.1.
        late = [reading("Claude week", 6, 40.0),
                reading("Claude week", 3, 43.0),
                reading("Claude week", 0, 46.0)]
        early = [reading("Claude week", 6, 40.0),
                 reading("Claude week", 3, 43.0),
                 reading("Claude week", 0.5, 46.0),
                 reading("Claude week", 0, 46.0)]

        self.assertAlmostEqual(
            admission.burn_rate(late, "Claude week", NOW), 1.0)
        self.assertAlmostEqual(
            admission.burn_rate(early, "Claude week", NOW), 1.0)
        # One more point landing just before NOW moves it by 1/6, not by 1.
        late[-1]["used_pct"] = 47.0
        self.assertAlmostEqual(
            admission.burn_rate(late, "Claude week", NOW), 7.0 / 6.0)

    def test_other_pools_readings_are_not_this_pools_burn(self):
        history = [reading("Gemini week", 1, 0.0),
                   reading("Gemini week", 0, 50.0),
                   reading("Claude week", 1, 10.0),
                   reading("Claude week", 0, 10.0)]

        self.assertAlmostEqual(
            admission.burn_rate(history, "Claude week", NOW), 0.0)

    def test_a_reset_in_the_hour_does_not_make_a_negative_burn(self):
        history = [reading("Claude week", 1, 90.0),
                   reading("Claude week", 0.5, 2.0),
                   reading("Claude week", 0, 4.0)]

        burn = admission.burn_rate(history, "Claude week", NOW)

        # Only the readings since the drop count: 2 points in half an hour.
        self.assertAlmostEqual(burn, 4.0)

    def test_one_reading_gives_no_burn(self):
        self.assertIsNone(admission.burn_rate(
            [reading("Claude week", 0, 5.0)], "Claude week", NOW))


def draw(pool, end_hours_ago, hours, tokens, coordinator=None):
    end = NOW - datetime.timedelta(hours=end_hours_ago)
    start = end - datetime.timedelta(hours=hours)
    fmt = "%Y-%m-%dT%H:%M:%SZ"
    record = {"pool": pool, "run": "r", "step": None, "tokens": tokens,
              "start": start.strftime(fmt), "end": end.strftime(fmt)}
    if coordinator is not None:
        record["coordinator"] = coordinator
    return record


def write_run(root, name, tokens, ended_hours_ago, coordinator):
    """A foreman run directory whose tokens.json drew `tokens` from the
    Claude pool and names `coordinator` (pool_draws reads it)."""
    directory = os.path.join(root, name)
    os.makedirs(directory)
    path = os.path.join(directory, "tokens.json")
    body = {"sessions": [{
        "role": "single", "name": "worker", "model": "claude-opus-5-5",
        "cost_usd": 1.0, "cache_creation_tokens": 0, "duration_s": 60,
        "usage": {"total_tokens": tokens, "cache_read_tokens": 0}}]}
    if coordinator is not None:
        body["coordinator"] = coordinator
    with open(path, "w", encoding="utf-8") as f:
        json.dump(body, f)
    when = (NOW - datetime.timedelta(hours=ended_hours_ago)).timestamp()
    os.utime(path, (when, when))


class CostEstimateTest(unittest.TestCase):
    """A job's cost rate is an estimate from what the pool's runs drew
    (pool_draws) against how far its meter rose (Main, 2026-11-08: Gemini
    week rose 3 points an hour with the job cost at zero)."""

    HISTORY = [reading("Gemini week", 6, 60.0),
               reading("Gemini week", 3, 63.0),
               reading("Gemini week", 0, 66.0)]
    DRAWS = [draw("Gemini week", 4, 0.5, 1000000),
             draw("Gemini week", 1, 0.5, 2000000),
             draw("Claude week", 1, 0.5, 9000000)]

    def test_the_estimate_is_the_median_run_of_the_pool(self):
        # 6 points rose over 3M tokens: 2 points a million. The median run,
        # 1.5M tokens, is 3 points, over the six-hour burn window.
        rate = admission.cost_estimate("Gemini week", self.HISTORY,
                                       self.DRAWS, NOW)

        self.assertAlmostEqual(rate, 3.0 / 6.0)

    def test_one_outsized_run_does_not_price_every_job(self):
        # Main, 2026-11-11 12:47 PST: one session of the day priced every
        # class-1 turn at 0.17 an hour, over a 0.25 budget at 0.17 burn.
        # Nine runs of 50,000 tokens and one of 5M: the median is 50,000.
        history = [reading("Claude week", 20, 50.0),
                   reading("Claude week", 0, 60.0)]
        draws = ([draw("Claude week", 1 + i / 10.0, 0.05, 50000)
                  for i in range(9)] +
                 [draw("Claude week", 2, 1.0, 5000000)])
        rate = admission.cost_estimate("Claude week", history, draws, NOW)

        self.assertAlmostEqual(rate, 50000 * 10.0 / 5450000 / 6.0)

    def test_a_job_is_priced_from_its_own_coordinators_runs(self):
        # Gray's runs are small, Main's large: Gray's job is priced at
        # Gray's median, at the pool's measured points a token.
        history = [reading("Claude week", 20, 50.0),
                   reading("Claude week", 0, 60.0)]
        draws = ([draw("Claude week", 1 + i / 10.0, 0.05, 40000, "gray")
                  for i in range(3)] +
                 [draw("Claude week", 3 + i, 1.0, 3000000, "main")
                  for i in range(3)])
        rate = admission.cost_estimate("Claude week", history, draws, NOW,
                                       coordinator="Gray")

        self.assertAlmostEqual(rate, 40000 * 10.0 / 9120000 / 6.0)

    def test_a_coordinator_with_no_runs_is_priced_at_the_pools_median(self):
        history = [reading("Claude week", 20, 50.0),
                   reading("Claude week", 0, 60.0)]
        draws = [draw("Claude week", 1, 0.5, 100000, "main"),
                 draw("Claude week", 2, 0.5, 200000, "main"),
                 draw("Claude week", 3, 0.5, 300000)]
        rate = admission.cost_estimate("Claude week", history, draws, NOW,
                                       coordinator="knuth")

        self.assertAlmostEqual(rate, 200000 * 10.0 / 600000 / 6.0)

    def test_no_draws_is_no_measure_and_costs_nothing(self):
        self.assertEqual(admission.cost_estimate(
            "Gemini week", self.HISTORY, [], NOW), 0.0)

    def test_a_meter_that_did_not_rise_is_no_measure(self):
        history = [reading("Gemini week", 6, 66.0),
                   reading("Gemini week", 0, 66.0)]

        self.assertEqual(admission.cost_estimate(
            "Gemini week", history, self.DRAWS, NOW), 0.0)

    def test_a_rate_estimate_is_not_a_before_expiry_spending_commitment(self):
        # 48 hours left at 60 of 95: 0.73 an hour of budget; the burn of the
        # last six hours is 0, the estimate 10 points over six hours.
        pool = weekly("Gemini week")
        history = [reading("Gemini week", 20, 50.0),
                   reading("Gemini week", 10, 60.0),
                   reading("Gemini week", 0, 60.0)]
        draws = [draw("Gemini week", 15, 0.5, 1000000)]

        decision = admission.admit(
            pool, history, {"priority": 3, "cost_rate": None, "draws": draws},
            [], [], NOW)

        self.assertTrue(decision.admitted)

    # A pool at 90 of 95 with 48 hours left: about 0.10 points an hour of
    # budget. It rose 10 points over the day, none in the last six hours.
    # Gray's three runs drew 10,000 tokens each, four others 5M each.
    LOW_BUDGET = [reading("Claude week", 20, 80.0),
                  reading("Claude week", 10, 90.0),
                  reading("Claude week", 0, 90.0)]

    def mixed_draws(self):
        return ([draw("Claude week", 15 + i, 0.1, 10000, "gray")
                 for i in range(3)] +
                [draw("Claude week", 11 + i, 1.0, 5000000)
                 for i in range(4)])

    def test_a_coordinators_median_does_not_gate_otherwise_fit_work(self):
        # Neither coordinator nor pool medians prove preferred future spend.
        job = {"priority": 3, "cost_rate": None, "draws": self.mixed_draws()}

        gray = admission.admit(weekly(), self.LOW_BUDGET,
                               dict(job, coordinator="Gray"), [], [], NOW)
        anyone = admission.admit(weekly(), self.LOW_BUDGET, job, [], [], NOW)

        self.assertTrue(gray.admitted, gray.reason)
        self.assertTrue(anyone.admitted)

    def test_a_given_cost_rate_is_not_estimated(self):
        pool = weekly("Gemini week")
        history = [reading("Gemini week", 6, 60.0),
                   reading("Gemini week", 3, 60.0),
                   reading("Gemini week", 0, 60.0)]
        draws = [draw("Gemini week", 1, 0.5, 1000000)]

        decision = admission.admit(
            pool, history, {"priority": 3, "cost_rate": 0.0, "draws": draws},
            [], [], NOW)

        self.assertTrue(decision.admitted)


class WarmTurnTest(unittest.TestCase):
    """A coordinator turn inside its cache lease is warm (Anthropic prompt
    caching: a 1-hour ephemeral entry, refreshed on each use); one after it
    is a cold resume, which writes the whole prefix again (measured: 92% of
    the tokens of a message after a gap over an hour, 1-2% under it)."""

    def admit(self, used, turn, **pool_extra):
        # Burning 2 points an hour at the line is over the budget.
        pool = weekly("Claude week", **pool_extra)
        history = [reading("Claude week", 3, used - 6.0),
                   reading("Claude week", 0, used)]
        return admission.admit(
            pool, history, {"priority": 3, "turn": turn}, [], [], NOW)

    def test_a_cold_turn_is_not_withheld_only_because_burn_is_high(self):
        self.assertTrue(self.admit(60.0, "cold").admitted)

    def test_a_warm_turn_skips_the_burn_check(self):
        self.assertTrue(self.admit(60.0, "warm").admitted)

    def test_a_warm_turn_never_skips_the_ceiling(self):
        decision = self.admit(95.0, "warm")

        self.assertFalse(decision.admitted)
        self.assertIn("ceiling", decision.reason)

    def test_a_pace_line_is_not_a_refusal_of_fit_warm_work(self):
        decision = self.admit(70.0, "warm", hold_over_pace=True)

        self.assertTrue(decision.admitted)

    def test_a_cold_turn_costs_at_least_a_cold_resume(self):
        # The pool rose 10 points over 1M tokens in a day, in runs of 50,000.
        # A cold resume writes at least COLD_RESUME_TOKENS.
        history = [reading("Claude week", 20, 50.0),
                   reading("Claude week", 0, 60.0)]
        draws = [draw("Claude week", 1 + i / 10.0, 0.05, 50000)
                 for i in range(20)]
        job = admission.cost_estimate("Claude week", history, draws, NOW)
        cold = admission.cost_estimate("Claude week", history, draws, NOW,
                                       turn="cold")

        self.assertGreater(cold, job)
        self.assertAlmostEqual(
            cold, admission.COLD_RESUME_TOKENS * 10.0 / 1000000
            / (admission.BURN_WINDOW.total_seconds() / 3600.0))

    def test_a_cold_turn_with_no_draws_costs_nothing_to_estimate(self):
        # Tokens become points at a measured rate; with none there is no
        # floor to apply.
        history = [reading("Claude week", 20, 50.0),
                   reading("Claude week", 0, 60.0)]

        self.assertEqual(0.0, admission.cost_estimate(
            "Claude week", history, [], NOW, turn="cold"))

    def test_main_takes_the_turn_flag(self):
        argv = ["check", "--pool", "Claude week", "--priority", "3",
                "--turn", "warm", "--cost-bound-points", "0"]
        with tempfile.TemporaryDirectory() as root:
            pools = os.path.join(root, "pools.toml")
            with open(pools, "w", encoding="utf-8") as f:
                f.write('[[pool]]\nname = "Claude week"\nkind = "weekly"\n'
                        'target = 95\n')
            history = os.path.join(root, "history.json")
            with open(history, "w", encoding="utf-8") as f:
                json.dump([reading("Claude week", 3, 54.0),
                           reading("Claude week", 0, 60.0)], f)
            code = admission.main(
                argv + ["--pools", pools, "--history", history, "--now",
                        "2026-11-04T12:00:00Z"], io.StringIO(), io.StringIO())

        self.assertEqual(code, 0)


class PaceLineTest(unittest.TestCase):
    """Pace-line diagnostics cannot withhold otherwise-fit work (P1)."""

    def admit(self, used, **job):
        # 48 hours to the reset of a 168-hour week: 120 elapsed, so the line
        # is 95 * 120 / 168 = 67.857.
        pool = weekly("Gemini week", hold_over_pace=True)
        history = [reading("Gemini week", 1, used),
                   reading("Gemini week", 0, used)]
        return admission.admit(
            pool, history, dict({"priority": 3}, **job), [], [], NOW)

    def test_a_job_over_the_pace_line_is_admitted_without_a_commitment(self):
        decision = self.admit(69.0)

        self.assertTrue(decision.admitted)

    def test_a_job_under_the_pace_line_is_admitted(self):
        self.assertTrue(self.admit(60.0).admitted)

    def test_a_pool_exactly_at_the_pace_line_is_admitted(self):
        # target 84: the line is 84 * 120 / 168 = 60.0 exactly.
        pool = weekly("Gemini week", target=84, hold_over_pace=True)

        for used, want in ((60.0, True), (60.1, True)):
            history = [reading("Gemini week", 1, used),
                       reading("Gemini week", 0, used)]
            decision = admission.admit(
                pool, history, {"priority": 3}, [], [], NOW)
            self.assertEqual(decision.admitted, want, used)

    def test_a_deciding_review_is_exempt_from_the_pace_line(self):
        self.assertTrue(self.admit(69.0, deciding=True).admitted)

    def test_a_deciding_review_still_stops_at_the_ceiling(self):
        self.assertFalse(self.admit(95.0, deciding=True).admitted)

    def test_a_pool_without_the_key_has_no_pace_line(self):
        history = [reading("Claude week", 1, 69.0),
                   reading("Claude week", 0, 69.0)]

        decision = admission.admit(
            weekly(), history, {"priority": 3}, [], [], NOW)

        self.assertTrue(decision.admitted)


class PriorityClassTest(unittest.TestCase):
    """Classes remain fallback priority inputs, never budget allocations."""

    # 48 hours to the reset at 47 used: a budget of exactly 1 point an hour.
    HISTORY = [reading("Claude week", 1, 47.0),
               reading("Claude week", 0, 47.0)]

    def admit(self, cost, **job):
        return admission.admit(
            weekly(), self.HISTORY, dict({"priority": 3, "cost_rate": cost},
                                         **job), [], [], NOW)

    def test_class_ranks_order_only_an_evidenced_scarcity(self):
        preferred = {"id": "preferred", "pool": "Claude week", "priority": 1,
                     "ready": True, "committed": True, "cost_bound_points": 47,
                     "service_seconds": 1, "expires_at": RESETS}
        for cls, want in ((1, True), (2, False), (3, False)):
            decision = admission.admit(weekly(), self.HISTORY,
                {"priority": 3, "class": cls, "cost_bound_points": 2},
                [], [preferred], NOW)
            self.assertEqual(decision.admitted, want, cls)

    def test_no_class_share_withholds_fit_work(self):
        for cost, want in ((0.6, {1: True, 2: True, 3: True}),
                           (0.9, {1: True, 2: True, 3: True})):
            for cls, admitted in want.items():
                decision = self.admit(cost, **{"class": cls})
                self.assertEqual(decision.admitted, admitted, (cost, cls))

    def test_class_3_can_use_surplus_without_a_share_refusal(self):
        decision = self.admit(0.6, **{"class": 3})

        self.assertTrue(decision.admitted)

    def test_a_job_with_no_class_gets_the_whole_budget(self):
        self.assertTrue(self.admit(0.9).admitted)
        self.assertTrue(self.admit(1.1).admitted)

    def test_deciding_work_needs_no_class_specific_burn_exemption(self):
        for cls, admitted in ((1, True), (2, True), (3, True)):
            decision = self.admit(5.0, deciding=True, **{"class": cls})
            self.assertEqual(decision.admitted, admitted, cls)

    def test_a_deciding_job_with_no_class_still_skips_the_burn_check(self):
        self.assertTrue(self.admit(5.0, deciding=True).admitted)

    def test_a_deciding_job_of_class_2_fits_inside_its_share(self):
        self.assertTrue(self.admit(0.7, deciding=True,
                                   **{"class": 2}).admitted)

    def test_the_ceiling_binds_every_class_of_deciding_job(self):
        history = [reading("Claude week", 1, 95.0),
                   reading("Claude week", 0, 95.0)]
        for cls in (1, 2, 3):
            decision = admission.admit(
                weekly(), history, {"priority": 1, "cost_rate": 0.0,
                                    "deciding": True, "class": cls},
                [], [], NOW)
            self.assertFalse(decision.admitted, cls)

    def test_an_exempt_job_reserves_its_cost_against_the_shared_ceiling(self):
        history = [reading("Claude week", 1, 94.0),
                   reading("Claude week", 0, 94.0)]
        decision = admission.admit(
            weekly(), history,
            {"priority": 1, "class": 1, "deciding": True,
             "cost_rate": 0.0, "cost_bound_points": 2.0}, [], [], NOW)

        self.assertFalse(decision.admitted)
        self.assertIn("ceiling", decision.reason)

    def test_an_exempt_job_cannot_reuse_another_jobs_reserved_headroom(self):
        history = [reading("Claude week", 0, 92.0)]
        decision = admission.admit(
            weekly(), history,
            {"priority": 1, "class": 1, "deciding": True,
             "cost_rate": 0.0, "cost_bound_points": 2.0,
             "reserved_points": {"Claude week": 2.0}}, [], [], NOW)

        self.assertFalse(decision.admitted)
        self.assertIn("ceiling", decision.reason)

    def test_escrow_does_not_impose_a_pace_refusal_when_headroom_remains(self):
        decision = admission.admit(
            weekly(), self.HISTORY,
            {"priority": 3, "cost_rate": 0.9,
             "reserved_points": {"Claude week": 12.0}}, [], [], NOW)

        self.assertTrue(decision.admitted)

    def test_a_deciding_job_of_class_2_is_not_held_by_the_pace_line(self):
        pool = weekly("Gemini week", hold_over_pace=True)
        history = [reading("Gemini week", 1, 69.0),
                   reading("Gemini week", 0, 69.0)]
        for cls, admitted in ((1, True), (2, True)):
            decision = admission.admit(
                pool, history, {"priority": 1, "cost_rate": 0.0,
                                "deciding": True, "class": cls},
                [], [], NOW)
            self.assertEqual(decision.admitted, admitted, cls)

    def test_a_warm_turn_is_still_free_in_every_class(self):
        for cls in (1, 2, 3):
            self.assertTrue(self.admit(5.0, turn="warm",
                                       **{"class": cls}).admitted, cls)

    def test_a_class_is_looked_up_by_name_and_unknown_is_class_3(self):
        table = {"knuth": 1, "hopper": 2}

        self.assertEqual(admission.class_of("Knuth", table), 1)
        self.assertEqual(admission.class_of("HOPPER", table), 2)
        self.assertEqual(admission.class_of("Somebody", table), 3)

    def test_the_shipped_table_gives_every_roster_row_a_class(self):
        import tell
        with open(tell.DEFAULT_EFFORTS, encoding="utf-8") as f:
            roster = tell.foremen(f.read())
        table = admission.read_classes(admission.DEFAULT_CLASSES)

        self.assertGreaterEqual(len(roster), 21)
        for name in roster:
            self.assertIn(name, table, name)
        self.assertEqual(table["knuth"], 1)
        self.assertEqual(table["hopper"], 2)
        self.assertEqual(table["lamport"], 3)
        # Main, 2026-11-13 (F888): the owner of the starvation fix runs as
        # class 1 until that fix lands.
        self.assertEqual(table["erlang"], 1)
        # Main, 2026-11-10 21:47 PST: the review-and-land queue serves
        # class-1 lands, and as class 3 its turns were deferred between GATEs.
        self.assertEqual(table["hamming"], 1)

    def test_a_table_that_cannot_be_read_is_no_answer(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "classes.toml")
            with open(path, "w", encoding="utf-8") as out:
                out.write("class1 = 7\n")

            with self.assertRaises(admission.InputError):
                admission.read_classes(path)
            with self.assertRaises(admission.InputError):
                admission.read_classes(os.path.join(tmp, "missing.toml"))

    def test_main_does_not_refuse_fit_work_based_on_coordinator_medians(self):
        # Keep real draw fixtures; neither median is evidence for refusal.
        with tempfile.TemporaryDirectory() as tmp:
            pools = os.path.join(tmp, "pools.toml")
            history = os.path.join(tmp, "history.json")
            runs = os.path.join(tmp, "runs")
            with open(pools, "w", encoding="utf-8") as out:
                out.write('[[pool]]\nname = "Claude week"\n'
                          'kind = "weekly"\ntarget = 95\n'
                          'providers = ["claude"]\n')
            with open(history, "w", encoding="utf-8") as out:
                json.dump(CostEstimateTest.LOW_BUDGET, out)
            for i in range(3):
                write_run(runs, "gray-%d" % i, 10000, 15 + i, "gray")
            for i in range(4):
                write_run(runs, "big-%d" % i, 5000000, 11 + i, None)
            argv = ["check", "--model", "claude", "--priority", "3",
                    "--cost-bound-points", "0",
                    "--pools", pools, "--history", history, "--runs", runs,
                    "--availability", os.path.join(tmp, "marks.json"),
                    "--now", "2026-11-04T12:00:00Z"]

            gray = io.StringIO()
            knuth = io.StringIO()
            self.assertEqual(admission.main(
                argv + ["--coordinator", "Gray"], io.StringIO(), gray), 0,
                gray.getvalue())
            self.assertEqual(admission.main(
                argv + ["--coordinator", "Knuth"], io.StringIO(), knuth), 0)
            self.assertEqual(knuth.getvalue(), "")

    def test_main_has_no_class_share_admission_allocation(self):
        with tempfile.TemporaryDirectory() as tmp:
            pools = os.path.join(tmp, "pools.toml")
            history = os.path.join(tmp, "history.json")
            with open(pools, "w", encoding="utf-8") as out:
                out.write('[[pool]]\nname = "Claude week"\n'
                          'kind = "weekly"\ntarget = 95\n'
                          'providers = ["claude"]\n')
            with open(history, "w", encoding="utf-8") as out:
                json.dump(self.HISTORY, out)
            argv = ["check", "--model", "claude", "--priority", "3",
                    "--cost-bound-points", "0",
                    "--pools", pools, "--history", history,
                    "--availability", os.path.join(tmp, "marks.json"),
                    "--now", "2026-11-04T12:00:00Z", "--cost-rate", "5",
                    "--deciding"]
            for coordinator, status in (("Knuth", 0), ("Hopper", 0),
                                        ("Lamport", 0), ("Nobody", 0)):
                refused = io.StringIO()
                self.assertEqual(
                    admission.main(
                        argv + ["--coordinator", coordinator],
                        io.StringIO(), refused), status, coordinator)
            self.assertEqual(
                admission.main(argv, io.StringIO(), io.StringIO()), 0)


class AdmitTest(unittest.TestCase):

    def admit(self, pool=None, history=None, job=None, running=(),
              queued=()):
        job = {"priority": 3, "cost_rate": 0.0, **(job or {})}
        if history is None:
            history = [reading("Claude week", 1, 46.0),
                       reading("Claude week", 0, 47.0)]
        return admission.admit(pool or weekly(), history, job, list(running),
                               list(queued), NOW)

    def test_a_job_that_fits_the_budget_starts(self):
        # Budget 1/h, burn 1/h, the job 0 of its own: 1 <= 1.
        self.assertTrue(self.admit().admitted)

    def test_a_rate_over_the_burn_budget_is_not_spending_evidence(self):
        decision = self.admit(job={"cost_rate": 0.5})

        self.assertTrue(decision.admitted)

    def test_a_burn_over_the_budget_does_not_withhold_fit_work(self):
        history = [reading("Claude week", 1, 40.0),
                   reading("Claude week", 0, 47.0)]

        decision = self.admit(history=history)

        self.assertTrue(decision.admitted)

    def test_no_reading_of_a_pace_pool_is_no_answer_and_refuses(self):
        decision = self.admit(history=[])

        self.assertFalse(decision.admitted)
        self.assertIn("no reading", decision.reason)

    def test_a_reading_older_than_a_day_is_no_answer(self):
        decision = self.admit(history=[reading("Claude week", 30, 10.0)])

        self.assertFalse(decision.admitted)
        self.assertIn("no reading", decision.reason)

    def test_a_pool_with_a_pace_and_one_reading_uses_a_zero_burn(self):
        decision = self.admit(history=[reading("Claude week", 0, 47.0)],
                              job={"cost_rate": 1.0})

        self.assertTrue(decision.admitted)

    def test_queued_priority_without_cost_and_service_is_not_evidence(self):
        decision = self.admit(queued=[{"pool": "Claude week", "priority": 1,
                                       "queued_at": "2026-11-04T11:00:00Z"}])

        self.assertTrue(decision.admitted)

    def test_queue_age_alone_is_not_evidence_for_withholding_capacity(self):
        decision = self.admit(
            job={"priority": 3, "queued_at": "2026-11-04T11:30:00Z"},
            queued=[{"pool": "Claude week", "priority": 3,
                     "queued_at": "2026-11-04T11:00:00Z"}])

        self.assertTrue(decision.admitted)

    def test_a_queued_job_of_another_pool_does_not_block(self):
        decision = self.admit(queued=[{"pool": "Gemini week", "priority": 1,
                                       "queued_at": "2026-11-04T11:00:00Z"}])

        self.assertTrue(decision.admitted)

    def test_a_lower_priority_queued_job_does_not_block(self):
        decision = self.admit(queued=[{"pool": "Claude week", "priority": 5,
                                       "queued_at": "2026-11-04T11:00:00Z"}])

        self.assertTrue(decision.admitted)


class ConcurrencyTest(unittest.TestCase):

    POOL = {"name": "Ollama Pro", "kind": "session", "concurrency": 3,
            "providers": ["ollama-cloud"]}

    def admit(self, running):
        return admission.admit(self.POOL, [], {"priority": 3}, running, [],
                               NOW)

    def test_a_pool_under_its_limit_starts_the_job(self):
        self.assertTrue(self.admit(["ollama-cloud", "ollama-cloud"]).admitted)

    def test_a_pool_at_its_limit_refuses(self):
        decision = self.admit(["ollama-cloud"] * 3)

        self.assertFalse(decision.admitted)
        self.assertIn("concurrency", decision.reason)
        self.assertIn("Ollama Pro", decision.reason)

    def test_jobs_of_other_providers_do_not_count(self):
        self.assertTrue(self.admit(["yubaba"] * 5 + ["ollama-cloud"]).admitted)

    def test_a_pool_without_a_pace_needs_no_reading(self):
        self.assertTrue(self.admit([]).admitted)

    def test_the_provider_of_a_model_is_the_part_before_the_slash(self):
        self.assertEqual(admission.provider_of("ollama-cloud/kimi-k3"),
                         "ollama-cloud")
        self.assertEqual(admission.provider_of("sonnet"), "claude")
        self.assertEqual(admission.provider_of("max/opus"), "claude")
        self.assertEqual(admission.provider_of("agy/gemini-x"), "agy")


class AgyRoutesTest(unittest.TestCase):
    """The agy pools are reached by the route of an entry, not a provider:
    agy serves the Gemini models and the Claude and GPT models from two
    weekly meters (F531; the Gemini panel ran at 2.8 points an hour against
    0.46 with nothing refusing)."""

    POOLS = [
        {"name": "Gemini week", "kind": "weekly", "target": 95,
         "routes": ["agy/gemini"]},
        {"name": "agy Claude/GPT week", "kind": "weekly", "target": 95,
         "routes": ["agy/claude", "agy/gpt"]}]
    # 159 hours to the reset at 26 used: a budget of (95 - 26) / 159 = 0.43
    # points an hour.
    RESETS = "2026-11-11T03:00:00Z"
    HOT = [reading("Gemini week", 1, 23.0, RESETS),
           reading("Gemini week", 0, 26.0, RESETS)]

    def names(self, entry):
        return [p["name"] for p in admission.pools_of(entry, self.POOLS)]

    def admit(self, entry, history, **job):
        return admission.admit_model(
            entry, self.POOLS, history, {"priority": 3, **job}, [], [], NOW)

    def test_a_route_prefix_reaches_the_pool_of_its_meter(self):
        self.assertEqual(self.names("agy/gemini-3.8-flash-high"),
                         ["Gemini week"])
        self.assertEqual(self.names("agy/gemini-4-argon-high"),
                         ["Gemini week"])
        self.assertEqual(self.names("agy/claude-opus-5-5-medium"),
                         ["agy Claude/GPT week"])
        self.assertEqual(self.names("agy/gpt-oss-120b-medium"),
                         ["agy Claude/GPT week"])

    def test_an_entry_outside_the_agy_routes_reaches_no_agy_pool(self):
        self.assertEqual(self.names("claude-opus-5-5"), [])
        self.assertEqual(self.names("ollama-cloud/gemini-x"), [])

    def test_a_hot_gemini_burn_does_not_withhold_fit_work(self):
        decision = self.admit("agy/gemini-3.8-flash-high", self.HOT)

        self.assertTrue(decision.admitted)

    def test_a_hot_gemini_week_does_not_refuse_a_claude_job_of_agy(self):
        cold = [reading("agy Claude/GPT week", 1, 10.0, self.RESETS),
                reading("agy Claude/GPT week", 0, 10.0, self.RESETS)]

        self.assertTrue(self.admit("agy/gpt-oss-120b-medium",
                                   self.HOT + cold).admitted)

    def test_a_deciding_review_is_admitted_over_the_budget(self):
        decision = self.admit("agy/gemini-3.8-flash-high", self.HOT,
                              priority=1, deciding=True)

        self.assertTrue(decision.admitted)

    def deciding_on_reserve_pool(self, used, hours_left=168):
        """A deciding review on a pool with russ's reserve: target 99, the
        reserve 10 whole at the start of the week, so the ceiling is 89."""
        pool = {"name": "Claude week", "kind": "weekly", "target": 99,
                "reserve": 10, "providers": ["claude"]}
        resets = (NOW + datetime.timedelta(hours=hours_left)).strftime(
            "%Y-%m-%dT%H:%M:%SZ")
        history = [reading("Claude week", 1, used - 2.0, resets),
                   reading("Claude week", 0, used, resets)]
        return admission.admit_model(
            "claude-opus-5-5", [pool], history,
            {"priority": 1, "deciding": True}, [], [], NOW)

    def test_a_deciding_review_skips_the_burn_but_not_the_ceiling(self):
        # Burning 2 points an hour at 88 of an 89 ceiling: admitted.
        self.assertTrue(self.deciding_on_reserve_pool(88.0).admitted)
        # At the ceiling and above it: refused, the reserve is russ's.
        for used in (89.0, 92.0):
            decision = self.deciding_on_reserve_pool(used)
            self.assertFalse(decision.admitted)
            self.assertIn("ceiling", decision.reason)

    def test_the_ceiling_of_a_deciding_review_follows_the_shrinking_reserve(
            self):
        # Half the week left: ceiling 94, so 90 is admitted.
        self.assertTrue(self.deciding_on_reserve_pool(90.0, 84).admitted)

    def test_an_ordinary_job_at_the_ceiling_is_refused_too(self):
        pool = {"name": "Claude week", "kind": "weekly", "target": 99,
                "reserve": 10, "providers": ["claude"]}
        # 48 hours left: the ceiling is 99 - 10 * 48 / 168 = 96.14.
        history = [reading("Claude week", 0, 96.5)]

        decision = admission.admit_model(
            "claude-opus-5-5", [pool], history, {"priority": 3}, [], [], NOW)

        self.assertFalse(decision.admitted)
        self.assertIn("ceiling", decision.reason)

    def test_a_deciding_review_with_no_reading_is_no_answer(self):
        pool = {"name": "Claude week", "kind": "weekly", "target": 99,
                "providers": ["claude"]}

        decision = admission.admit_model(
            "claude-opus-5-5", [pool], [], {"priority": 1, "deciding": True},
            [], [], NOW)

        self.assertFalse(decision.admitted)

    def test_a_deciding_review_still_waits_for_a_concurrency_limit(self):
        pools = [dict(self.POOLS[0], concurrency=1, providers=["agy"])]

        decision = admission.admit_model(
            "agy/gemini-x", pools, self.HOT,
            {"priority": 1, "deciding": True}, ["agy/gemini-y"], [], NOW)

        self.assertFalse(decision.admitted)
        self.assertIn("concurrency", decision.reason)

    def test_main_passes_the_deciding_flag_to_the_budget(self):
        with tempfile.TemporaryDirectory() as tmp:
            pools = os.path.join(tmp, "pools.toml")
            history = os.path.join(tmp, "history.json")
            with open(pools, "w", encoding="utf-8") as out:
                out.write('[[pool]]\nname = "Gemini week"\n'
                          'kind = "weekly"\ntarget = 95\n'
                          'routes = ["agy/gemini"]\n')
            with open(history, "w", encoding="utf-8") as out:
                json.dump(self.HOT, out)
            argv = ["check", "--model", "agy/gemini-x", "--priority", "3",
                    "--cost-bound-points", "0",
                    "--pools", pools, "--history", history,
                    "--availability", os.path.join(tmp, "marks.json"),
                    "--now", "2026-11-04T12:00:00Z"]
            refused = io.StringIO()
            self.assertEqual(admission.main(argv, io.StringIO(), refused), 0)
            self.assertEqual(refused.getvalue(), "")
            self.assertEqual(admission.main(
                argv + ["--deciding"], io.StringIO(), io.StringIO()), 0)


class ModelTest(unittest.TestCase):
    """A job is named by its model: the pools of its provider judge it."""

    POOLS = [
        {"name": "Claude week", "kind": "weekly", "target": 95,
         "providers": ["claude"]},
        {"name": "Claude session", "kind": "session",
         "providers": ["claude"]},
        {"name": "Ollama Pro", "kind": "session", "concurrency": 1,
         "providers": ["ollama-cloud"]},
        {"name": "Yubaba", "kind": "daily"}]

    def test_the_provider_of_a_claude_model_is_claude(self):
        self.assertEqual(admission.provider_of("claude-opus-5-5"), "claude")
        self.assertEqual(admission.provider_of("opencode-go/kimi-k3"),
                         "opencode-go")

    def test_a_model_belongs_to_the_pools_that_list_its_provider(self):
        names = [p["name"] for p in
                 admission.pools_of("claude-opus-5-5", self.POOLS)]

        self.assertEqual(names, ["Claude week", "Claude session"])

    def test_a_model_of_no_pool_is_admitted(self):
        decision = admission.admit_model(
            "yubaba/qwen3.8-27b", self.POOLS, [], {"priority": 3}, [], [],
            NOW)

        self.assertTrue(decision.admitted)

    def test_the_first_refusing_pool_refuses_the_job(self):
        decision = admission.admit_model(
            "claude-opus-5-5", self.POOLS, [], {"priority": 3}, [], [], NOW)

        # The week has no reading: no answer.
        self.assertFalse(decision.admitted)
        self.assertIn("Claude week", decision.reason)

    def test_running_models_come_from_foreman_command_lines(self):
        with tempfile.TemporaryDirectory() as proc:
            for pid, argv in (
                    ("11", ["python3", "-I", "/x/foreman.py", "s", "/l", "p",
                            "--model", "ollama-cloud/kimi-k3"]),
                    ("12", ["python3", "foreman.py", "--model=claude-x",
                            "--review-backend", "opencode",
                            "--review-model", "ollama-cloud/glm"]),
                    ("13", ["python3", "other.py", "--model", "claude-y"]),
                    ("14", ["python3", "-I", "/x/foreman.py", "--model",
                            "ollama-cloud/self"])):
                os.makedirs(os.path.join(proc, pid))
                with open(os.path.join(proc, pid, "cmdline"), "wb") as f:
                    f.write("\0".join(argv).encode() + b"\0")
            os.makedirs(os.path.join(proc, "self"))

            jobs = admission.running_models(proc, {14})

        # One entry per process, not per flag.
        self.assertEqual(sorted(jobs), [
            ["max/claude-x", "ollama-cloud/glm"],
            ["ollama-cloud/kimi-k3"]])

    def test_a_process_with_two_models_of_a_pool_counts_once(self):
        pool = {"name": "Ollama Pro", "concurrency": 2,
                "providers": ["ollama-cloud"]}
        jobs = [["ollama-cloud/a", "ollama-cloud/b"]]

        self.assertIsNone(admission.concurrency_refusal(pool, jobs))

    def test_the_backend_of_a_process_names_its_pool_provider(self):
        with tempfile.TemporaryDirectory() as proc:
            for pid, argv in (
                    ("11", ["python3", "-I", "/x/foreman.py", "--backend",
                            "agy", "--model", "gemini-x"]),
                    ("12", ["python3", "-I", "/x/foreman.py", "--model",
                            "opus"])):
                os.makedirs(os.path.join(proc, pid))
                with open(os.path.join(proc, pid, "cmdline"), "wb") as f:
                    f.write("\0".join(argv).encode() + b"\0")

            jobs = admission.running_models(proc, set())

        self.assertEqual(sorted(jobs), [
            ["agy/gemini-x", "agy/gemini-x"], ["max/opus"]])

    def test_two_readings_at_one_time_give_no_burn_rate(self):
        history = [reading("P", 0, 40.0), reading("P", 0, 41.0)]

        self.assertIsNone(admission.burn_rate(history, "P", NOW))

    def test_a_reading_with_no_reset_time_is_no_budget_not_a_crash(self):
        pool = {"name": "P", "kind": "weekly"}
        row = dict(reading("P", 0, 40.0), resets=None)

        reason = admission.budget_refusal(pool, [row], {}, NOW)

        self.assertIn("reset", reason)

    def jobs_of(self, *argv):
        with tempfile.TemporaryDirectory() as proc:
            os.makedirs(os.path.join(proc, "11"))
            with open(os.path.join(proc, "11", "cmdline"), "wb") as f:
                f.write("\0".join(
                    ["python3", "-I", "/x/foreman.py", *argv]).encode()
                    + b"\0")
            return admission.running_models(proc, set())

    def test_the_backend_is_resolved_as_foreman_does(self):
        # The review backend defaults to agy; auto takes a bare name that
        # is not Claude's to agy; a slash is opencode's.
        self.assertEqual(
            self.jobs_of("--model", "opus", "--review-model", "gemini-3-pro"),
            [["max/opus", "agy/gemini-3-pro"]])
        self.assertEqual(self.jobs_of("--model", "gemini-3-pro"),
                         [["agy/gemini-3-pro", "agy/gemini-3-pro"]])
        self.assertEqual(
            self.jobs_of("--backend", "agy", "--review-backend", "claude",
                         "--review-model", "sonnet", "--model", "g-1"),
            [["agy/g-1", "max/sonnet"]])
        # An agy review of a worker that is not agy's needs --review-model:
        # foreman refuses the run without it, so none is counted.
        self.assertEqual(self.jobs_of("--model", "p/m"), [["p/m"]])
        self.assertEqual(
            self.jobs_of("--model", "p/m", "--review-backend", "opencode"),
            [["p/m", "p/m"]])

    def test_a_single_run_has_no_review_entry(self):
        self.assertEqual(self.jobs_of("--single", "--model", "g-1"),
                         [["agy/g-1"]])
        self.assertEqual(
            self.jobs_of("--read-only", "--single", "--model", "opus"),
            [["max/opus"]])

    def test_a_context_suffix_does_not_hide_a_route_mark(self):
        self.assertEqual(admission.mark_entry("opus[1m]"), "max/opus")
        self.assertEqual(admission.mark_entry("claude"), "max/claude")

    def test_providers_are_compared_in_lower_case(self):
        pool = {"name": "P", "concurrency": 1, "providers": ["Ollama-Cloud"]}

        reason = admission.concurrency_refusal(pool, [["ollama-cloud/a"]])

        self.assertIn("concurrency limit", reason)

    def test_a_route_mark_refuses_a_bare_claude_model(self):
        with tempfile.TemporaryDirectory() as tmp:
            marks = os.path.join(tmp, "marks.json")
            with open(marks, "w", encoding="utf-8") as f:
                json.dump({"marks": {"max": {
                    "until": None, "reason": "weekly 4% left"}}}, f)

            why = admission.mark_refusal("opus", marks, True, NOW)

        self.assertIn("weekly 4% left", why)

    def test_an_agy_model_mark_refuses_the_agy_entry(self):
        with tempfile.TemporaryDirectory() as tmp:
            marks = os.path.join(tmp, "marks.json")
            with open(marks, "w", encoding="utf-8") as f:
                json.dump({"marks": {"agy/gemini-x": {
                    "until": None, "reason": "quota"}}}, f)

            why = admission.mark_refusal("agy/gemini-x", marks, True, NOW)

        self.assertIn("quota", why)


class CommandTest(unittest.TestCase):

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.pools = os.path.join(tmp.name, "pools.toml")
        self.history = os.path.join(tmp.name, "pools_history.json")
        with open(self.pools, "w", encoding="utf-8") as f:
            f.write('[[pool]]\nname = "Claude week"\nkind = "weekly"\n'
                    'target = 95\n\n[[pool]]\nname = "Ollama Pro"\n'
                    'kind = "session"\nconcurrency = 1\n'
                    'providers = ["ollama-cloud"]\n')
        with open(self.history, "w", encoding="utf-8") as f:
            json.dump([reading("Claude week", 1, 46.0),
                       reading("Claude week", 0, 47.0)], f)

    def run_main(self, *argv):
        out, err = io.StringIO(), io.StringIO()
        code = admission.main(
            ["check", "--pools", self.pools, "--history", self.history,
             "--now", "2026-11-04T12:00:00Z", "--cost-bound-points", "0",
             *argv], out, err)
        return code, out.getvalue(), err.getvalue()

    def test_an_admitted_job_exits_zero(self):
        code, out, err = self.run_main("--pool", "Claude week",
                                       "--priority", "3")

        self.assertEqual((code, err), (0, ""))
        self.assertIn("admitted", out)

    def test_a_refused_job_exits_one_and_says_why(self):
        code, _, err = self.run_main(
            "--pool", "Claude week", "--priority", "3",
            "--cost-bound-points", "49")

        self.assertEqual(code, 1)
        self.assertIn("ceiling", err)

    def test_a_malformed_queued_element_is_refused_with_a_reason(self):
        for queued in ('[{"pool": "Claude week"}]', '["x"]', '{"a": 1}',
                       '[{"pool": "Claude week", "priority": "high"}]'):
            with self.subTest(queued=queued):
                code, _, err = self.run_main(
                    "--pool", "Claude week", "--priority", "3",
                    "--queued", queued)

                self.assertEqual(code, admission.NOT_CAPACITY)
                self.assertIn("--queued", err)
                self.assertNotIn("Traceback", err)

    def test_the_running_providers_are_counted(self):
        code, _, err = self.run_main(
            "--pool", "Ollama Pro", "--priority", "3",
            "--running", "ollama-cloud/kimi-k3")

        self.assertEqual(code, 1)
        self.assertIn("concurrency", err)

    def test_a_model_is_judged_by_the_pools_of_its_provider(self):
        with open(self.pools, "a", encoding="utf-8") as f:
            f.write('\n[[pool]]\nname = "Ollama Pro"\nkind = "session"\n'
                    'concurrency = 1\nproviders = ["ollama-cloud"]\n')
        code, _, err = self.run_main(
            "--model", "ollama-cloud/kimi-k3", "--priority", "3",
            "--running", "ollama-cloud/glm")

        self.assertEqual(code, 1)
        self.assertIn("concurrency", err)

    def test_a_partial_local_pools_file_keeps_the_seed_pools(self):
        with open(self.pools, "w", encoding="utf-8") as f:
            f.write('lane_roots = ["~/x"]\n')

        code, _, err = self.run_main(
            "--model", "ollama-cloud/x", "--priority", "3",
            "--running", "ollama-cloud/a", "--running", "ollama-cloud/b",
            "--running", "ollama-cloud/c")

        self.assertEqual(code, 1)
        self.assertIn("concurrency", err)

    def test_a_missing_pools_file_is_no_answer_and_refuses(self):
        os.remove(self.pools)

        code, _, err = self.run_main("--model", "claude-opus-5-5",
                                     "--priority", "3")

        self.assertEqual(code, admission.NOT_CAPACITY)
        self.assertIn("pools", err)

    def test_excluded_pids_are_not_counted(self):
        with tempfile.TemporaryDirectory() as proc:
            os.makedirs(os.path.join(proc, "21"))
            with open(os.path.join(proc, "21", "cmdline"), "wb") as f:
                f.write(b"python3\0-I\0/x/foreman.py\0--model\0"
                        b"ollama-cloud/a\0")

            code, _, err = self.run_main(
                "--model", "ollama-cloud/b", "--priority", "3",
                "--running-from-proc", proc, "--exclude-pid", "21")

        self.assertEqual((code, err), (0, ""))

    def test_a_missing_history_leaves_a_pace_pool_without_a_reading(self):
        with open(self.pools, "a", encoding="utf-8") as f:
            f.write('\n[[pool]]\nname = "Claude week 2"\nkind = "weekly"\n'
                    'providers = ["claude"]\n')
        os.remove(self.history)

        code, _, err = self.run_main("--model", "claude-opus-5-5",
                                     "--priority", "3")

        self.assertEqual(code, 1)
        self.assertIn("no reading", err)

    def test_an_unknown_pool_is_no_answer_and_refuses(self):
        code, _, err = self.run_main("--pool", "Nope", "--priority", "3")

        self.assertEqual(code, admission.NOT_CAPACITY)
        self.assertIn("no pool named Nope", err)

    def test_an_unreadable_history_is_no_answer_and_refuses(self):
        with open(self.history, "w", encoding="utf-8") as f:
            f.write("not json")

        code, _, err = self.run_main("--pool", "Claude week",
                                     "--priority", "3")

        self.assertEqual(code, admission.NOT_CAPACITY)
        self.assertIn("history", err)


POOL = "Anthropic API credit"
NEXT_MONTH = "2026-12-10T00:00:00Z"


class ApiCreditTest(unittest.TestCase):
    """An `api/MODEL` job draws the Anthropic API credit, which the Console
    meter reads (F531): the pool is paced like the others, and a ledger that
    may count less than was spent admits nothing."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.pools = os.path.join(tmp.name, "pools.toml")
        self.history = os.path.join(tmp.name, "pools_history.json")
        self.ledger = os.path.join(tmp.name, "ledger.jsonl")
        self.availability = os.path.join(tmp.name, "availability.json")
        with open(self.pools, "w", encoding="utf-8") as f:
            f.write('[[pool]]\nname = "Anthropic API credit"\n'
                    'kind = "monthly"\ntarget = 95\nproviders = ["api"]\n')
        self.rows([reading(POOL, 1, 1.0, NEXT_MONTH),
                   reading(POOL, 0, 1.0, NEXT_MONTH)])

    def rows(self, rows):
        with open(self.history, "w", encoding="utf-8") as f:
            json.dump(rows, f)

    def run_main(self, model, *extra, pools=True, ledger=None):
        out, err = io.StringIO(), io.StringIO()
        argv = ["check", "--history", self.history, "--api-ledger",
                ledger or self.ledger, "--cost-bound-points", "0",
                "--availability", self.availability,
                "--now", "2026-11-04T12:00:00Z", "--model", model,
                "--priority", "3", *extra]
        if pools:
            argv += ["--pools", self.pools]
        code = admission.main(argv, out, err)
        return code, out.getvalue(), err.getvalue()

    def poison(self):
        with open(self.ledger + ".poisoned", "w", encoding="utf-8") as f:
            f.write("a reply was lost\n")

    def test_an_api_job_is_judged_by_the_credit_pool(self):
        self.assertEqual(self.run_main("api/claude-opus-5-5")[0], 0)
        self.rows([reading(POOL, 0, 96.0, NEXT_MONTH)])

        code, _, err = self.run_main("api/claude-opus-5-5")

        self.assertEqual(code, 1)
        self.assertIn("Anthropic API credit", err)
        self.assertIn("ceiling", err)

    def test_a_poisoned_ledger_refuses_every_api_job(self):
        with open(self.ledger + ".poisoned", "w", encoding="utf-8") as f:
            f.write("a reply was lost\n")

        code, _, err = self.run_main("api/claude-opus-5-5")

        self.assertEqual(code, admission.NOT_CAPACITY)
        self.assertIn("poisoned", err)
        self.assertIn("a reply was lost", err)

    def test_the_seed_has_the_credit_pool(self):
        # With no pools file at all, an api/ job is still paced.
        with tempfile.TemporaryDirectory() as home, mock.patch.dict(
                os.environ, {"HOME": home}):
            os.environ.pop("DCFS_POOLS", None)
            self.assertEqual(
                self.run_main("api/claude-opus-5-5", pools=False)[0], 0)
            self.rows([reading(POOL, 0, 96.0, NEXT_MONTH)])
            code, _, err = self.run_main("api/claude-opus-5-5", pools=False)
        self.assertEqual(code, 1)
        self.assertIn("ceiling", err)
        seed = admission.model_chain.load_config(
            admission.model_chain.config_seed("pools.toml"),
            admission.model_chain.config_seed("pools.toml"))["pool"]
        pool, = [p for p in seed if p.get("name") == POOL]
        self.assertEqual((pool["kind"], pool["meter"], pool["reading"],
                          pool["target"], pool["providers"]),
                         ("monthly", "console_balance", POOL, 95, ["api"]))

    def test_an_api_job_that_matches_no_pool_is_refused(self):
        # A local pools file replaces the seed's pools as a whole, so this
        # one leaves api/ with no pool.
        with open(self.pools, "w", encoding="utf-8") as f:
            f.write('[[pool]]\nname = "Other"\nkind = "session"\n'
                    'providers = ["ollama-cloud"]\n')
        code, _, err = self.run_main("api/claude-opus-5-5")
        other = self.run_main("ollama-cloud/kimi-k3")[0]

        self.assertEqual(code, admission.NOT_CAPACITY)
        self.assertIn("no pool", err)
        self.assertEqual(other, 0)

    def test_a_ledger_path_with_no_home_is_no_answer_for_an_api_job(self):
        with mock.patch.dict(os.environ, {}, clear=False):
            os.environ.pop("HOME", None)
            code, _, err = self.run_main("api/claude-opus-5-5",
                                         ledger="~/ledger.jsonl")
            other = self.run_main("ollama-cloud/kimi-k3",
                                  ledger="~/ledger.jsonl")[0]
        self.assertEqual(code, admission.NOT_CAPACITY)
        self.assertIn("ledger", err)
        self.assertEqual(other, 0)

    def test_the_pool_name_form_checks_the_ledger_of_the_api_pool(self):
        self.poison()

        code, _, err = self.run_main("api/x")
        by_pool = admission.main(
            ["check", "--pools", self.pools, "--history", self.history,
             "--api-ledger", self.ledger, "--availability",
             self.availability, "--now", "2026-11-04T12:00:00Z",
             "--pool", POOL, "--priority", "3"], io.StringIO(),
            io.StringIO())

        self.assertEqual((code, by_pool),
                         (admission.NOT_CAPACITY, admission.NOT_CAPACITY))
        self.assertIn("poisoned", err)

    def test_the_pool_name_form_reads_the_providers_in_lower_case(self):
        self.poison()
        with open(self.pools, "w", encoding="utf-8") as f:
            f.write('[[pool]]\nname = "Anthropic API credit"\n'
                    'kind = "monthly"\ntarget = 95\nproviders = ["API"]\n')

        by_pool = admission.main(
            ["check", "--pools", self.pools, "--history", self.history,
             "--api-ledger", self.ledger, "--availability",
             self.availability, "--now", "2026-11-04T12:00:00Z",
             "--pool", POOL, "--priority", "3"], io.StringIO(),
            io.StringIO())

        self.assertEqual(by_pool, admission.NOT_CAPACITY)

    def test_a_poison_marker_does_not_stop_a_max_job(self):
        self.poison()
        for model in ("max/opus", "claude-opus-5-5", "opus"):
            self.assertEqual(self.run_main(model)[0], 0, model)

    def test_a_poisoned_ledger_does_not_stop_other_models(self):
        with open(self.ledger + ".poisoned", "w", encoding="utf-8") as f:
            f.write("a reply was lost\n")

        self.assertEqual(self.run_main("ollama-cloud/kimi-k3")[0], 0)


class MarkTest(unittest.TestCase):
    """A model whose provider the model_chain marks exhausted is refused,
    named or picked (Main's rule for F430, 2026-11-05)."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.pools = os.path.join(tmp.name, "pools.toml")
        self.history = os.path.join(tmp.name, "pools_history.json")
        self.marks = os.path.join(tmp.name, "model_availability.json")
        # These cases judge marks alone: no pools, not the seed's.
        seed = os.path.join(tmp.name, "seed.toml")
        with open(seed, "w", encoding="utf-8") as f:
            f.write("")
        patch = mock.patch.object(admission.model_chain, "config_seed",
                                  return_value=seed)
        patch.start()
        self.addCleanup(patch.stop)
        with open(self.pools, "w", encoding="utf-8") as f:
            f.write("")
        with open(self.history, "w", encoding="utf-8") as f:
            json.dump([], f)

    def write_marks(self, marks):
        with open(self.marks, "w", encoding="utf-8") as f:
            json.dump({"marks": marks}, f)

    def run_main(self, model, *argv):
        out, err = io.StringIO(), io.StringIO()
        code = admission.main(
            ["check", "--pools", self.pools, "--history", self.history,
             "--availability", self.marks, "--now", "2026-11-04T12:00:00Z",
             "--model", model, "--priority", "3", *argv], out, err)
        return code, err.getvalue()

    def test_a_named_model_of_an_exhausted_provider_is_refused(self):
        self.write_marks({"ollama-cloud": {
            "until": "2026-11-04T18:00:00Z", "reason": "weekly cap"}})

        code, err = self.run_main("ollama-cloud/glm-5")

        self.assertEqual(code, 1)
        self.assertIn("ollama-cloud", err)
        self.assertIn("weekly cap", err)

    def test_a_mark_on_the_model_or_its_variant_refuses_too(self):
        self.write_marks({"ollama-cloud/glm-5": {
            "until": None, "reason": "gone"}})

        self.assertEqual(self.run_main("ollama-cloud/glm-5#high")[0], 1)
        self.assertEqual(self.run_main("ollama-cloud/other")[0], 0)

    def test_an_expired_mark_or_no_marks_file_admits(self):
        self.write_marks({"ollama-cloud": {
            "until": "2026-11-04T11:00:00Z", "reason": "old"}})
        self.assertEqual(self.run_main("ollama-cloud/glm-5")[0], 0)

        os.unlink(self.marks)
        self.assertEqual(self.run_main("ollama-cloud/glm-5")[0], 0)

    def test_the_non_deciding_mark_spares_a_deciding_review(self):
        self.write_marks({"ollama-cloud@non-deciding": {
            "until": None, "reason": "reserved"}})

        self.assertEqual(self.run_main("ollama-cloud/glm-5")[0], 1)
        self.assertEqual(
            self.run_main("ollama-cloud/glm-5", "--deciding")[0], 0)

    def test_an_unreadable_marks_file_is_no_answer_and_refuses(self):
        with open(self.marks, "w", encoding="utf-8") as f:
            f.write("not json")

        code, err = self.run_main("ollama-cloud/glm-5")

        self.assertEqual(code, admission.NOT_CAPACITY)
        self.assertIn("no answer", err)


class PreferredWitnessTest(unittest.TestCase):
    def preferred(self, **extra):
        return dict({"id": "preferred", "pool": "Claude week", "priority": 1,
                     "ready": True, "committed": True,
                     "cost_bound_points": 2, "service_seconds": 1,
                     "expires_at": RESETS}, **extra)

    def refusal(self, queued):
        return admission.admission_policy.scarcity_refusal(
            weekly(), [reading("Claude week", 0, 92)],
            {"id": "mine", "priority": 3, "cost_bound_points": 2},
            queued, NOW, 95)

    def test_incomplete_or_uncommitted_evidence_cannot_refuse(self):
        for change in ({"ready": False}, {"committed": False},
                       {"depends": ["unfinished"]},
                       {"eligible_pools": ["Claude week", "alternative"]},
                       {"service_seconds": None}, {"cost_bound_points": None},
                       {"service_seconds": 1e300},
                       {"expires_at": NOW.isoformat()}):
            with self.subTest(change=change):
                self.assertIsNone(self.refusal([self.preferred(**change)]))

    def test_duplicate_identity_never_creates_extra_quota(self):
        item = self.preferred(cost_bound_points=1)
        self.assertIsNone(self.refusal([item, item]))
        self.assertIsNone(self.refusal([
            self.preferred(), self.preferred(cost_bound_points=1)]))

    def test_individually_feasible_jobs_need_a_joint_service_witness(self):
        expiry = (NOW + datetime.timedelta(seconds=3)).isoformat()
        jobs = [self.preferred(id=name, cost_bound_points=1,
                              service_seconds=2, expires_at=expiry)
                for name in ("first", "second")]
        self.assertIsNone(self.refusal(jobs))
        jobs[1]["service_seconds"] = 1
        self.assertIn('"committed_points": 2', self.refusal(jobs))

    def test_expired_and_impossible_claims_do_not_donate_priority(self):
        for expiry, remaining in ((NOW.isoformat(), 0), (RESETS, 1e300)):
            job = {"class": 3, "work_claims": [{"owner": "worker",
                   "priority": 1, "expires_at": expiry,
                   "remaining_service_seconds": remaining}]}
            self.assertEqual(admission.admission_policy.inherited(job, NOW),
                             (3, None, []))


class DependencySupplyTest(unittest.TestCase):
    def pool(self, name, **extra):
        return dict({"name": name, "providers": ["worker"], "target": 10,
                     "window_seconds": 2}, **extra)

    def history(self, name, used=0, seconds=2):
        reset = NOW + datetime.timedelta(seconds=seconds)
        return {"pool": name, "used_pct": used, "when": NOW.isoformat(),
                "resets": reset.isoformat()}

    def supply(self, pools, history, costs, seconds=6, service=1):
        ending = NOW + datetime.timedelta(seconds=seconds)
        return admission.dependencies.joint_supply(
            pools, history, costs, NOW, ending,
            service, stale_after=admission.STALE)

    def test_chain_discovery_keeps_joint_pools_and_deduplicates_shared_models(self):
        role = admission.model_chain.Role(["worker/model"], ["other/model"])
        chains = admission.model_chain.Chains(
            {"author": role, "review": role}, {})
        pools = [self.pool("week"), self.pool("month"),
                 self.pool("other", providers=["other"])]
        routes = admission.dependencies.worker_routes(
            chains, ["author", "review"],
            lambda model: admission.pools_of(model, pools))
        self.assertEqual({row["model"]: row["pools"] for row in routes}, {
            "worker/model": ["month", "week"], "other/model": ["other"]})
        self.assertEqual(routes[0]["roles"], ["author", "review"])

    def test_a_depleted_codrawn_long_pool_makes_short_supply_unreachable(self):
        pools = [self.pool("short", concurrency=1),
                 self.pool("long", window_seconds=100)]
        result = self.supply(pools, [self.history("short"),
            self.history("long", used=10, seconds=100)],
            {"short": 1, "long": 1}, service=None)
        self.assertEqual(result["units"], 0)

    def test_joint_supply_uses_cost_units_and_independent_reset_clocks(self):
        pools = [self.pool("short", concurrency=1),
                 self.pool("long", window_seconds=4, target=8)]
        result = self.supply(pools, [self.history("short"),
            self.history("long", seconds=4)], {"short": 2, "long": 4})
        self.assertEqual(result["units"], 4)
        # Expand compact batches independently: still check every start, not
        # just the aggregate capacity of the two visible meters.
        actual = []
        for row in result["schedule"]:
            for index in range(row["units"]):
                start = admission.parse_time(row["starts_at"])
                start += datetime.timedelta(
                    seconds=index * row["spacing_seconds"])
                actual.append(start.isoformat())
        self.assertEqual(actual,
            [(NOW + datetime.timedelta(seconds=second)).isoformat()
             for second in (0, 1, 4, 5)])

    def starts(self, result):
        return [(admission.parse_time(row["starts_at"]) + datetime.timedelta(
                    seconds=index // row["slots"] * row["spacing_seconds"]
                    )).isoformat()
                for row in result["schedule"] for index in range(row["units"])]

    def test_a_k_slot_route_starts_k_jobs_per_service_interval(self):
        # Main 397: k x the slot-seconds before the end over the job duration.
        pool = self.pool("local", concurrency=3, window_seconds=100,
                         target=100)
        result = self.supply([pool], [self.history("local", seconds=100)],
                             {"local": 1}, seconds=4, service=2)
        self.assertEqual(result["units"], 6)
        self.assertEqual(self.starts(result), [
            (NOW + datetime.timedelta(seconds=second)).isoformat()
            for second in (0, 0, 0, 2, 2, 2)])

    def test_a_metered_route_is_bound_by_jointly_reachable_quota(self):
        # Main 397: no slot limit, so no duration is needed; the quota that
        # every co-drawn pool still reaches before the end bounds it.
        pools = [self.pool("short", target=2),
                 self.pool("long", window_seconds=100, target=10)]
        rows = [self.history("short"), self.history("long", seconds=100)]
        result = self.supply(pools, rows, {"short": 1, "long": 1},
                             service=None)
        self.assertEqual(result["units"], 6)
        rows[1]["used_pct"] = 7
        self.assertEqual(self.supply(pools, rows, {"short": 1, "long": 1},
                                     service=None)["units"], 3)

    def test_a_route_with_slots_and_quota_takes_the_fewer(self):
        pool = self.pool("local", concurrency=3, window_seconds=100, target=4)
        rows = [self.history("local", seconds=100)]
        self.assertEqual(self.supply([pool], rows, {"local": 1}, seconds=4,
                                     service=2)["units"], 4)
        pool["target"] = 100
        self.assertEqual(self.supply([pool], rows, {"local": 1}, seconds=4,
                                     service=2)["units"], 6)

    def test_slots_with_an_unknown_duration_or_no_bound_stay_unknown(self):
        pool = self.pool("local", concurrency=3, window_seconds=100)
        result = self.supply([pool], [self.history("local", seconds=100)],
                             {"local": 1}, service=None)
        self.assertIsNone(result["units"])
        self.assertIn("service", result["reason"])
        # A zero window with no slot limit retains no budget to bound it.
        result = self.supply([self.pool("free", window_seconds=0)], [],
                             {"free": 1}, service=1)
        self.assertIsNone(result["units"])
        self.assertIn("unbounded", result["reason"])

    def test_zero_window_supply_is_service_capacity_not_infinite_quota(self):
        pool = self.pool("local", window_seconds=0, concurrency=1)
        result = self.supply([pool], [], {"local": 0}, seconds=4)
        self.assertEqual(result["units"], 4)
        result = self.supply([pool], [], {"local": 0}, service=None)
        self.assertIsNone(result["units"])
        self.assertIn("service", result["reason"])

    def test_missing_period_cost_or_meter_is_uncertainty_not_zero_supply(self):
        for pools, rows, costs in (
                ([self.pool("one", concurrency=1, window_seconds=None)],
                 [self.history("one")], {"one": 1}),
                ([self.pool("one", concurrency=1)], [], {"one": 1}),
                ([self.pool("one", concurrency=1)],
                 [self.history("one")], {})):
            with self.subTest(pools=pools, rows=rows, costs=costs):
                self.assertIsNone(self.supply(pools, rows, costs)["units"])

    def test_unrepresentable_service_arithmetic_is_reported_not_a_crash(self):
        pool = self.pool("local", window_seconds=0, concurrency=1)
        result = self.supply([pool], [], {"local": 0}, service=5e-324)
        self.assertIsNone(result["units"])
        self.assertIn("arithmetic", result["reason"])

    def test_zero_window_service_still_requires_a_fit_instantaneous_unit(self):
        pool = self.pool("local", window_seconds=0, concurrency=1)
        self.assertEqual(self.supply([pool], [], {"local": 11})["units"], 0)

    def test_small_joint_supply_cells_match_independent_schedule_enumeration(self):
        # Enumerate complete subsets of integer launch instants independently
        # of the production batch algorithm (the reference's launch charging).
        for short in (0, 1, 2):
            for long in (1, 2, 3):
                for used in (0, 1):
                    for service in (1, 2):
                        for horizon in (1, 2, 3, 4):
                            possible = []
                            for mask in range(1 << horizon):
                                starts = [tick for tick in range(horizon)
                                          if mask & (1 << tick)]
                                if any(b - a < service for a, b in
                                       zip(starts, starts[1:])):
                                    continue
                                valid = True
                                windows = ((short, 0), (long, used))
                                for period, initial in windows:
                                    epochs = {}
                                    for tick in starts:
                                        epoch = (tick // period
                                                 if period else tick)
                                        epochs[epoch] = epochs.get(epoch, 0) + 1
                                    valid = valid and all(
                                        count + (initial if epoch == 0
                                                 else 0) <= 1
                                        for epoch, count in epochs.items())
                                if valid:
                                    possible.append(len(starts))
                            pools = [self.pool("short", target=1,
                                concurrency=1, window_seconds=short),
                                self.pool("long", target=1,
                                          window_seconds=long)]
                            rows = [self.history("short", seconds=short),
                                    self.history("long", used=used,
                                                 seconds=long)]
                            result = self.supply(pools, rows, {"short": 1,
                                "long": 1}, seconds=horizon, service=service)
                            self.assertEqual(result["units"], max(possible),
                                (short, long, used, service, horizon, result))


class MainTranscriptTest(unittest.TestCase):
    """Main 400: Main's cost is read from its own session transcripts."""

    def entry(self, ident, seconds, reads, **extra):
        when = NOW + datetime.timedelta(seconds=seconds)
        return dict({"type": "assistant", "isSidechain": False,
                     "timestamp": when.isoformat().replace("+00:00", "Z"),
                     "message": {"id": ident, "usage": {
                         "cache_read_input_tokens": 0, "iterations": [
                             {"cache_read_input_tokens": reads}]}}}, **extra)

    def test_main_reads_count_each_message_once_inside_the_span(self):
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory) / "session.jsonl"
            # A message is written once per content block with one usage.
            lines = [self.entry("m1", -50, 100), self.entry("m1", -50, 100),
                     self.entry("m2", -10, 40), self.entry("old", -500, 7),
                     self.entry("late", 10, 9),
                     {"type": "user", "timestamp": NOW.isoformat()}]
            path.write_text("".join(json.dumps(item) + "\n"
                                    for item in lines) + "not json\n")
            body = admission.funding.read_main(
                directory, NOW - datetime.timedelta(seconds=100), NOW)
            self.assertEqual(body["reads"], 140)
            self.assertEqual(body["messages"], 2)
            self.assertEqual(body["source"], directory)

    def test_an_unreadable_transcript_directory_is_unknown(self):
        with tempfile.TemporaryDirectory() as directory:
            body = admission.funding.read_main(
                os.path.join(directory, "missing"), NOW, NOW)
            self.assertIsNone(body["reads"])
            self.assertIn("missing", body["reason"])


class FundingMeasurementTest(unittest.TestCase):
    def episode(self, **extra):
        return dict({"id": "turn-1", "owner": "owner", "state": "/sessions/one",
            "pools": ["coordinator"], "reads": 20, "service_seconds": 10,
            "started_at": (NOW - datetime.timedelta(seconds=10)).isoformat(),
            "ended_at": NOW.isoformat(),
            "source": "synthetic stamped turn"}, **extra)

    def worker(self, reads=100, **extra):
        return dict({"parent": "turn-1", "owner": "owner",
            "state": "/sessions/one", "model": "worker/model",
            "pools": ["short", "long"], "reads": reads,
            "service_seconds": 6, "ended_at": NOW.isoformat(),
            "source": "synthetic worker usage " + str(reads)}, **extra)

    def measure(self, episodes, workers, rates=None):
        rates = rates if rates is not None else {
            "coordinator": {"points_per_read": 0.1},
            "short": {"points_per_read": 0.01},
            "long": {"points_per_read": 0.02}}
        return admission.funding.measure(episodes, workers, rates, NOW)

    def test_coordinator_cost_is_divided_by_its_attributed_joint_worker_spend(self):
        body = self.measure([self.episode()], [self.worker(), self.worker(300)])
        sample, = body["samples"]
        self.assertEqual(sample["coordinator_points_per_unit"],
                         {"coordinator": 1})
        self.assertEqual(sample["worker_costs"], {"short": 2, "long": 4})
        self.assertEqual(sample["points_per_dependent_point"],
                         {"coordinator": {"short": 0.5, "long": 0.25}})
        self.assertEqual(sample["coordinator_seconds_per_unit"], 5)
        self.assertEqual(sample["worker_service_seconds"], 6)
        self.assertEqual(sample["units"], 2)
        self.assertEqual(sample["owner"], "owner")
        self.assertEqual(body["uncertain"], [])

    def test_cross_owner_state_or_turn_usage_cannot_supply_a_denominator(self):
        for change in ({"parent": "other"}, {"owner": "other"},
                       {"state": "/sessions/other"}):
            body = self.measure([self.episode()], [self.worker(**change)])
            self.assertEqual(body["samples"], [])
            self.assertTrue(body["uncertain"])

    def test_mixed_profiles_and_missing_rates_are_reported_not_apportioned(self):
        body = self.measure([self.episode()], [self.worker(),
            self.worker(model="other/model")])
        self.assertEqual(body["samples"], [])
        self.assertIn("mixed", body["uncertain"][0]["reason"])
        body = self.measure([self.episode()], [self.worker()], {
            "coordinator": {"points_per_read": 0.1}})
        self.assertEqual(body["samples"], [])
        self.assertIn("rate", body["uncertain"][0]["reason"])

    def test_future_or_unknown_worker_usage_is_not_measurement_evidence(self):
        future = (NOW + datetime.timedelta(seconds=1)).isoformat()
        for change in ({"reads": None}, {"reads": True},
                       {"service_seconds": None}, {"ended_at": future}):
            body = self.measure([self.episode()], [self.worker(**change)])
            self.assertEqual(body["samples"], [])
            self.assertTrue(body["uncertain"])

    def test_partial_worker_evidence_invalidates_the_funding_episode(self):
        body = admission.funding.measure([self.episode()], [self.worker()], {
            "coordinator": {"points_per_read": 0.1},
            "short": {"points_per_read": 0.01},
            "long": {"points_per_read": 0.02}}, NOW, issues=[{
                "episode": "turn-1", "owner": "owner",
                "reason": "one worker output is incomplete"}])
        self.assertEqual(body["samples"], [])
        self.assertTrue(body["uncertain"])

    def test_nonfinite_funding_ratio_is_uncertainty_not_serialized_infinity(self):
        body = self.measure([self.episode()], [self.worker()], {
            "coordinator": {"points_per_read": 0.1},
            "short": {"points_per_read": 5e-324},
            "long": {"points_per_read": 0.02}})
        self.assertEqual(body["samples"], [])
        self.assertIn("arithmetic", body["uncertain"][0]["reason"])

    def test_a_turn_end_before_its_last_spend_is_not_a_funding_stamp(self):
        with tempfile.TemporaryDirectory() as directory:
            state = pathlib.Path(directory) / "one.session.json"
            state.write_text(json.dumps({"model": "coord/model"}))
            origin = {"reservation": "turn-1", "coordinator": "owner",
                      "coordinator_state": str(state), "type": "dcfs_turn",
                      "model": "coord/model", "backend": "opencode"}
            events = [dict(origin, event="start", timestamp=int((NOW -
                        datetime.timedelta(seconds=10)).timestamp() * 1000)),
                {"type": "step_finish", "timestamp": int((NOW -
                    datetime.timedelta(seconds=2)).timestamp() * 1000),
                 "part": {"tokens": {"cache": {"read": 20}}}},
                dict(origin, event="end", timestamp=int((NOW -
                    datetime.timedelta(seconds=4)).timestamp() * 1000))]
            pathlib.Path(str(state) + ".turns.jsonl").write_text(
                "".join(json.dumps(event) + "\n" for event in events))
            rows, issues = admission.funding.read_episodes(directory,
                lambda model: [{"name": "coordinator"}],
                NOW - datetime.timedelta(hours=1), NOW)
            self.assertEqual(rows, [])
            self.assertTrue(issues)

    def test_historical_turn_uses_its_stamped_model_not_the_current_session_model(self):
        with tempfile.TemporaryDirectory() as directory:
            state = pathlib.Path(directory) / "one.session.json"
            state.write_text(json.dumps({"model": "changed/model"}))
            origin = {"reservation": "turn-1", "coordinator": "owner",
                      "coordinator_state": str(state), "type": "dcfs_turn",
                      "model": "original/model", "backend": "opencode"}
            events = [dict(origin, event="start", timestamp=int((NOW -
                datetime.timedelta(seconds=10)).timestamp() * 1000)),
                {"type": "step_finish", "timestamp": int((NOW -
                    datetime.timedelta(seconds=5)).timestamp() * 1000),
                 "part": {"tokens": {"cache": {"read": 20}}}},
                dict(origin, event="end", timestamp=int(NOW.timestamp() * 1000))]
            pathlib.Path(str(state) + ".turns.jsonl").write_text(
                "".join(json.dumps(event) + "\n" for event in events))
            rows, issues = admission.funding.read_episodes(directory,
                lambda model: [{"name": model}],
                NOW - datetime.timedelta(hours=1), NOW)
            self.assertEqual(issues, [])
            self.assertEqual(rows[0]["pools"], ["original/model"])

    def test_measure_cli_reads_linked_stamped_turns_and_worker_usage(self):
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            sessions = root / "sessions"
            sessions.mkdir()
            state = sessions / "foreman-1.session.json"
            state.write_text(json.dumps({"model": "coord/model",
                                         "backend": "opencode"}))
            def event(kind, seconds, **extra):
                return dict({"type": kind, "timestamp": int((NOW +
                    datetime.timedelta(seconds=seconds)).timestamp() * 1000)},
                    **extra)
            origin = {"reservation": "turn-1", "coordinator": "owner",
                      "coordinator_state": str(state), "model": "coord/model",
                      "backend": "opencode"}
            events = [event("dcfs_turn", 0, event="start",
                            origins=[{"sender": "main"}], **origin),
                event("step_finish", 120,
                      part={"tokens": {"cache": {"read": 20}}}),
                event("dcfs_turn", 180, event="end", **origin)]
            pathlib.Path(str(state) + ".turns.jsonl").write_text(
                "".join(json.dumps(item) + "\n" for item in events))
            runs = root / "runs"
            run = runs / "one"
            run.mkdir(parents=True)
            (run / "tokens.json").write_text(json.dumps({
                "coordinator": "owner", "coordinator_turn": "turn-1",
                "coordinator_state": str(state), "sessions": [{
                    "backend": "opencode", "model": "worker/model",
                    "name": "worker", "duration_s": 60,
                    "usage": {"cache_read_tokens": 100}}]}))
            (run / "worker.jsonl").write_text("".join(json.dumps(item) + "\n"
                for item in [event("step_start", 60),
                    event("step_finish", 120,
                          part={"tokens": {"cache": {"read": 100}}})]))
            pools = root / "pools.toml"
            pools.write_text('[[pool]]\nname="coordinator"\n'
                'providers=["coord"]\nkind="weekly"\ntarget=95\n'
                '[[pool]]\nname="short"\nproviders=["worker"]\n'
                'kind="weekly"\ntarget=95\n'
                '[[pool]]\nname="long"\nproviders=["worker"]\n'
                'kind="weekly"\ntarget=95\n'
                '[[pool]]\nname="local"\nproviders=["worker"]\n'
                'window_seconds=0\nconcurrency=1\n')
            history = root / "history.json"
            ending = NOW + datetime.timedelta(seconds=300)
            history.write_text(json.dumps([{"pool": pool,
                "when": when.isoformat(), "used_pct": points,
                "resets": RESETS} for pool, rise in (("coordinator", 2),
                    ("short", 10), ("long", 20))
                for when, points in ((NOW, 0), (ending, rise))]))
            out = root / "measurements.json"
            transcripts = root / "main"
            transcripts.mkdir()
            (transcripts / "main.jsonl").write_text(json.dumps({
                "type": "assistant", "timestamp": NOW.isoformat(),
                "message": {"id": "m1", "usage": {
                    "cache_read_input_tokens": 500}}}) + "\n")
            error = io.StringIO()
            status = admission.main(["measure", "--sessions", str(sessions),
                "--runs", str(runs), "--pools", str(pools),
                "--history", str(history), "--out", str(out),
                "--main-transcripts", str(transcripts),
                "--now", ending.isoformat()], io.StringIO(), error)
            self.assertEqual((status, error.getvalue()), (0, ""))
            body = json.loads(out.read_text())
            sample, = body["funding"]["samples"]
            self.assertEqual(sample["coordinator_points_per_unit"],
                             {"coordinator": 2})
            self.assertEqual(sample["worker_costs"], {
                "short": 10, "long": 20, "local": 0})
            self.assertIsNone(sample["points_per_dependent_point"][
                "coordinator"]["local"])
            # Chain funding (Main 392-393): tokens per dependent job, not
            # points, so a seat move re-prices at admission.
            chain = body["funding"]["chain"]["owner"]
            self.assertEqual((chain["tokens_per_job"], chain["jobs"]), (20, 1))
            # Main 400: Main's transcript reads, over the job its message
            # started through the coordinator's turn.
            chain = body["funding"]["chain"]["main"]
            self.assertEqual((chain["tokens_per_job"], chain["jobs"]), (500, 1))


if __name__ == "__main__":
    unittest.main()
