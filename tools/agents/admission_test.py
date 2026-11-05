# SPDX-License-Identifier: MIT
"""Tests for admission: whether a foreman job may start now, from a pool's
pace target, its burn over the last hour and the jobs already running."""

import datetime
import io
import json
import os
import tempfile
import unittest

import admission

NOW = datetime.datetime(2026, 11, 4, 12, 0, 0, tzinfo=datetime.timezone.utc)
RESETS = "2026-11-06T12:00:00Z"  # 48 hours after NOW.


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

    def test_a_pool_past_its_target_has_no_budget(self):
        self.assertEqual(admission.budget_rate(96.0, 95, RESETS, NOW), 0.0)

    def test_the_burn_is_the_rise_over_the_last_hour(self):
        history = [reading("Claude week", 3, 10.0),
                   reading("Claude week", 1, 40.0),
                   reading("Claude week", 0.5, 41.0),
                   reading("Claude week", 0, 42.0)]

        burn = admission.burn_rate(history, "Claude week", NOW)

        # From the reading an hour before NOW (40) to NOW (42): 2 an hour.
        self.assertAlmostEqual(burn, 2.0)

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

    def test_a_job_whose_cost_over_the_burn_exceeds_the_budget_waits(self):
        decision = self.admit(job={"cost_rate": 0.5})

        self.assertFalse(decision.admitted)
        self.assertIn("budget", decision.reason)
        self.assertIn("Claude week", decision.reason)

    def test_a_burn_over_the_budget_refuses_every_job(self):
        history = [reading("Claude week", 1, 40.0),
                   reading("Claude week", 0, 47.0)]

        decision = self.admit(history=history)

        self.assertFalse(decision.admitted)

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

    def test_a_higher_priority_queued_job_goes_first(self):
        decision = self.admit(queued=[{"pool": "Claude week", "priority": 1,
                                       "queued_at": "2026-11-04T11:00:00Z"}])

        self.assertFalse(decision.admitted)
        self.assertIn("priority", decision.reason)

    def test_an_equal_priority_job_queued_earlier_goes_first(self):
        decision = self.admit(
            job={"priority": 3, "queued_at": "2026-11-04T11:30:00Z"},
            queued=[{"pool": "Claude week", "priority": 3,
                     "queued_at": "2026-11-04T11:00:00Z"}])

        self.assertFalse(decision.admitted)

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
        self.assertEqual(admission.provider_of("claude-opus-5-5"),
                         "claude-opus-5-5")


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
             "--now", "2026-11-04T12:00:00Z", *argv], out, err)
        return code, out.getvalue(), err.getvalue()

    def test_an_admitted_job_exits_zero(self):
        code, out, err = self.run_main("--pool", "Claude week",
                                       "--priority", "3")

        self.assertEqual((code, err), (0, ""))
        self.assertIn("admitted", out)

    def test_a_refused_job_exits_one_and_says_why(self):
        code, _, err = self.run_main(
            "--pool", "Claude week", "--priority", "3",
            "--cost-rate", "2")

        self.assertEqual(code, 1)
        self.assertIn("budget", err)

    def test_the_running_providers_are_counted(self):
        code, _, err = self.run_main(
            "--pool", "Ollama Pro", "--priority", "3",
            "--running", "ollama-cloud/kimi-k3")

        self.assertEqual(code, 1)
        self.assertIn("concurrency", err)

    def test_an_unknown_pool_is_no_answer_and_refuses(self):
        code, _, err = self.run_main("--pool", "Nope", "--priority", "3")

        self.assertEqual(code, 1)
        self.assertIn("no pool named Nope", err)

    def test_an_unreadable_history_is_no_answer_and_refuses(self):
        with open(self.history, "w", encoding="utf-8") as f:
            f.write("not json")

        code, _, err = self.run_main("--pool", "Claude week",
                                     "--priority", "3")

        self.assertEqual(code, 1)
        self.assertIn("history", err)


if __name__ == "__main__":
    unittest.main()
