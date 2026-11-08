# SPDX-License-Identifier: MIT
"""Tests for api_audit.py: the Console's drop against the ledger's cost
after each API run (plan step F633)."""

import datetime
import os
import tempfile
import unittest

import api_audit
import api_credit
import hermetic_home

UTC = datetime.timezone.utc
START = datetime.datetime(2026, 11, 7, 1, 46, 14, tzinfo=UTC)
END = datetime.datetime(2026, 12, 10, tzinfo=UTC)
MODEL = "claude-opus-5-5"
CENT = 10_000
FULL = 200_000_000

setUpModule = hermetic_home.set_up_module
tearDownModule = hermetic_home.tear_down_module


def at(minute):
    return datetime.datetime(2026, 11, 8, 12, minute, 0, tzinfo=UTC)


class AuditCase(unittest.TestCase):

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.ledger = os.path.join(self.dir.name, "ledger.jsonl")
        api_credit.write_window(self.ledger, START, END)
        self.run_number = 0

    def spend(self, dollars, minute=1):
        """One settled request, as the proxy writes it."""
        self.run_number += 1
        key = "k%d" % self.run_number
        api_credit.reserve(self.ledger, at(minute), MODEL, 1.0, "run", key)
        api_credit.record(self.ledger, at(minute), MODEL, dollars, "run",
                          settles=key)

    def audit(self, left_micro, minute):
        return api_audit.audit(self.ledger, START, END, left_micro,
                               at(minute))

    def baseline(self, left_micro=FULL, minute=0):
        self.assertEqual(self.audit(left_micro, minute).status, "baseline")


class AuditTest(AuditCase):

    def test_the_first_reading_is_a_baseline_and_judges_nothing(self):
        verdict = self.audit(FULL, 0)

        self.assertEqual(verdict.status, "baseline")
        self.assertIsNone(api_credit.poisoned(self.ledger))

    def test_a_drop_within_a_cent_of_the_cost_matches(self):
        self.baseline()
        self.spend(0.1908)

        verdict = self.audit(FULL - 20 * CENT, 2)

        self.assertEqual(verdict.status, "ok")
        self.assertIsNone(api_credit.poisoned(self.ledger))

    def test_a_drop_of_exactly_a_cent_more_than_the_cost_matches(self):
        # Two whole-cent readings are each off by less than a cent, so their
        # difference is off by less than a cent: a gap of exactly one cent
        # can be rounding, and only a larger one is real.
        self.baseline()
        self.spend(0.19)

        self.assertEqual(self.audit(FULL - 20 * CENT, 2).status, "ok")

    def test_a_drop_over_a_cent_more_than_the_cost_poisons_the_route(self):
        self.baseline()
        self.spend(0.18)

        verdict = self.audit(FULL - 20 * CENT - 1, 2)

        self.assertEqual(verdict.status, "poisoned")
        why = api_credit.poisoned(self.ledger)
        self.assertIn("Console", why)
        self.assertIn("0.20", why)
        self.assertIn("0.18", why)

    def test_the_baseline_stays_where_a_gap_found_it(self):
        self.baseline()
        self.spend(0.18)
        self.audit(FULL - 20 * CENT - 1, 2)

        # The next reading is judged against the same baseline.
        self.assertEqual(self.audit(FULL - 20 * CENT - 1, 3).status,
                         "poisoned")

    def test_a_drop_short_of_the_cost_waits_for_the_next_audit(self):
        # The Console can lag a run's usage: one short audit is not judged.
        self.baseline()
        self.spend(0.30)

        first = self.audit(FULL - 28 * CENT, 2)

        self.assertEqual(first.status, "short")
        self.assertIsNone(api_credit.poisoned(self.ledger))

    def test_a_drop_that_catches_up_clears_the_wait(self):
        self.baseline()
        self.spend(0.30)
        self.audit(FULL - 28 * CENT, 2)

        self.assertEqual(self.audit(FULL - 30 * CENT, 3).status, "ok")
        self.spend(0.30, minute=4)
        self.assertEqual(self.audit(FULL - 60 * CENT, 5).status, "ok")

    def test_a_drop_still_short_at_the_next_audit_poisons_the_route(self):
        self.baseline()
        self.spend(0.30)
        self.audit(FULL - 28 * CENT, 2)

        verdict = self.audit(FULL - 28 * CENT, 3)

        self.assertEqual(verdict.status, "poisoned")
        self.assertIn("Console", api_credit.poisoned(self.ledger))

    def test_spend_before_the_baseline_is_not_judged(self):
        self.spend(5.0, minute=0)
        self.baseline(FULL - 500 * CENT, minute=1)

        self.assertEqual(self.audit(FULL - 500 * CENT, 2).status, "ok")

    def test_a_new_window_starts_a_new_baseline(self):
        self.baseline()
        self.spend(0.5)
        later = START + datetime.timedelta(days=1)

        verdict = api_audit.audit(self.ledger, later, END, FULL, at(2))

        self.assertEqual(verdict.status, "baseline")

    def test_a_balance_that_rose_is_judged_not_taken_as_a_baseline(self):
        # The promotion only falls within its window: a rise is the Console
        # lagging or misreading, not a new start, and clears nothing.
        self.baseline(FULL - 5 * CENT)
        api_audit.note_unaudited(self.ledger)

        verdict = self.audit(FULL, 2)

        self.assertEqual(verdict.status, "short")
        self.assertEqual(api_audit.load(self.ledger)["unaudited"], 1)

    def test_a_request_in_flight_leaves_the_run_unaudited(self):
        # An open reserve lets any Console drop pass as "ok", so a
        # mispricing could never show: judge nothing while one is open.
        self.baseline()
        api_credit.reserve(self.ledger, at(1), MODEL, 1.0, "other", "open")
        api_audit.note_unaudited(self.ledger)

        verdict = self.audit(FULL - 50 * CENT, 2)

        self.assertEqual(verdict.status, "busy")
        self.assertEqual(api_audit.load(self.ledger)["unaudited"], 1)
        self.assertIsNone(api_credit.poisoned(self.ledger))

    def test_an_older_reading_changes_nothing(self):
        self.baseline(minute=5)
        self.spend(0.18, minute=6)

        verdict = self.audit(FULL - 99 * CENT, 3)

        self.assertEqual(verdict.status, "stale")
        self.assertIsNone(api_credit.poisoned(self.ledger))


class UnauditedTest(AuditCase):

    def test_a_route_with_unaudited_runs_is_refused_at_the_limit(self):
        for _ in range(api_audit.MAX_UNAUDITED - 1):
            api_audit.note_unaudited(self.ledger)
        self.assertIsNone(api_audit.refusal(self.ledger))

        api_audit.note_unaudited(self.ledger)

        self.assertIn("not audited", api_audit.refusal(self.ledger))

    def test_an_audit_that_ran_clears_the_count(self):
        for _ in range(api_audit.MAX_UNAUDITED):
            api_audit.note_unaudited(self.ledger)
        self.audit(FULL, 0)

        self.assertIsNone(api_audit.refusal(self.ledger))

    def test_a_malformed_baseline_is_an_error_not_a_crash(self):
        with open(self.ledger + api_audit.AUDIT_SUFFIX, "w",
                  encoding="utf-8") as f:
            f.write('{"unaudited": 0, "short": false, "baseline": 7}\n')

        with self.assertRaises(api_credit.CreditError):
            api_audit.load(self.ledger)

    def test_a_ledger_with_no_audit_state_is_not_refused(self):
        self.assertIsNone(api_audit.refusal(self.ledger))


class MarginTest(unittest.TestCase):

    def test_the_margin_is_what_three_unaudited_runs_can_hide(self):
        # api_credit.MARGIN_MICRO is derived in its comment: the mispricing
        # of the runs that may go unaudited, plus two readings' rounding.
        hidden = (api_audit.MAX_UNAUDITED * api_credit.RUN_MAX_MICRO
                  * api_credit.MISPRICE)

        self.assertEqual(api_credit.MARGIN_MICRO,
                         round(hidden) + 2 * api_audit.CENT_MICRO)


if __name__ == "__main__":
    unittest.main()
