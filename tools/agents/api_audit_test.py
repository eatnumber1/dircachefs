# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests for api_audit.py: the Console's drop against the ledger's cost
after each API run (plan step F633)."""

import datetime
import os
import sys
import tempfile
import unittest
from unittest import mock

import api_audit
import api_credit
import hermetic_home

UTC = datetime.timezone.utc
START = datetime.datetime(2026, 11, 7, 1, 46, 14, tzinfo=UTC)
END = datetime.datetime(2026, 12, 10, tzinfo=UTC)
# Set from the readme= argument BUILD.bazel passes (main below).
README = {"path": None}

MODEL = "claude-opus-5-5"
CENT = 10_000
FULL = 200_000_000

setUpModule = hermetic_home.set_up_module
tearDownModule = hermetic_home.tear_down_module


def at(minute):
    """`minute` minutes after 12:00 on the day of the tests."""
    return datetime.datetime(2026, 11, 8, 12, 0, 0, tzinfo=UTC) \
        + datetime.timedelta(minutes=minute)


class AuditCase(unittest.TestCase):

    def setUp(self):
        # These scenarios are laid out on a half-hour scale; the live value
        # (LAG_SETTLE_SECONDS) is pinned by LagMeasurementTest in
        # api_credit_test.
        patcher = mock.patch.object(api_credit, "LAG_SETTLE_SECONDS", 1800)
        patcher.start()
        self.addCleanup(patcher.stop)
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.ledger = os.path.join(self.dir.name, "ledger.jsonl")
        api_credit.write_window(self.ledger, START, END)
        self.run_number = 0

    def spend(self, dollars, minute=1, bound=False):
        """One settled request, as the proxy writes it; `bound` for one
        charged at its reserve because its usage was not seen."""
        self.run_number += 1
        key = "k%d" % self.run_number
        api_credit.reserve(self.ledger, at(minute), MODEL, 1.0, "run", key)
        extra = {"bound": True} if bound else {}
        api_credit.record(self.ledger, at(minute), MODEL, dollars, "run",
                          settles=key, **extra)

    def audit(self, left_micro, minute):
        return api_audit.audit(self.ledger, START, END, left_micro,
                               at(minute))

    def baseline(self, left_micro=FULL, minute=0):
        self.assertEqual(self.audit(left_micro, minute).status, "baseline")


class AuditTest(AuditCase):

    def test_a_reply_charged_at_its_reserve_is_at_most_what_it_cost(self):
        # Its usage was not seen, so the row is a bound: the Console may
        # show less, down to nothing, and that is no undercount.
        self.baseline()
        self.spend(1.0, bound=True)

        first = self.audit(FULL - 20 * CENT, 40)
        self.spend(0.0, minute=41)
        second = self.audit(FULL - 40 * CENT, 80)

        self.assertEqual((first.status, second.status), ("ok", "ok"))
        self.assertIsNone(api_credit.poisoned(self.ledger))

    def test_what_a_bound_row_hid_is_used_up_by_the_drops_it_explains(self):
        self.baseline()
        self.spend(1.0, bound=True)
        self.assertEqual(self.audit(FULL - 20 * CENT, 40).status, "ok")

        verdict = self.audit(FULL - 110 * CENT, 41)

        self.assertEqual(verdict.status, "poisoned")

    def test_slack_a_bound_row_left_unused_expires_after_an_audit(self):
        self.baseline()
        self.spend(1.0, bound=True)
        self.assertEqual(self.audit(FULL, 40).status, "ok")
        self.assertEqual(self.audit(FULL, 41).status, "ok")

        verdict = self.audit(FULL - 50 * CENT, 42)

        self.assertEqual(verdict.status, "poisoned")

    def test_a_drop_past_a_bound_row_still_poisons(self):
        self.baseline()
        self.spend(1.0, bound=True)

        verdict = self.audit(FULL - 102 * CENT, 2)

        self.assertEqual(verdict.status, "poisoned")

    def test_the_first_reading_is_a_baseline_and_judges_nothing(self):
        verdict = self.audit(FULL, 0)

        self.assertEqual(verdict.status, "baseline")
        self.assertIsNone(api_credit.poisoned(self.ledger))

    def test_a_drop_within_a_cent_of_the_cost_matches(self):
        self.baseline()
        self.spend(0.1908)

        verdict = self.audit(FULL - 20 * CENT, 40)

        self.assertEqual(verdict.status, "ok")
        self.assertIsNone(api_credit.poisoned(self.ledger))

    def test_a_drop_of_exactly_a_cent_more_than_the_cost_matches(self):
        # Two whole-cent readings are each off by less than a cent, so their
        # difference is off by less than a cent: a gap of exactly one cent
        # can be rounding, and only a larger one is real.
        self.baseline()
        self.spend(0.19)

        self.assertEqual(self.audit(FULL - 20 * CENT, 40).status, "ok")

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

        first = self.audit(FULL - 28 * CENT, 40)

        self.assertEqual(first.status, "short")
        self.assertIsNone(api_credit.poisoned(self.ledger))

    def test_a_short_audit_inside_the_settle_time_is_not_counted(self):
        # Opus r6 S6: the Console may lag by up to LAG_SETTLE_SECONDS, so
        # two back-to-back runs with a lagging Console are no undercount.
        self.baseline()
        self.spend(0.30)

        verdicts = [self.audit(FULL - 28 * CENT, minute).status
                    for minute in (2, 3, 4)]

        self.assertEqual(verdicts, ["busy"] * 3)
        self.assertIsNone(api_credit.poisoned(self.ledger))
        self.assertEqual(self.audit(FULL - 30 * CENT, 40).status, "ok")

    def test_a_short_audit_with_a_request_in_flight_is_not_counted(self):
        self.baseline()
        self.spend(0.30)
        api_credit.reserve(self.ledger, at(2), MODEL, 1.0, "run", "orphan")

        self.assertEqual(self.audit(FULL - 28 * CENT, 60).status, "busy")

    def test_a_drop_that_catches_up_clears_the_wait(self):
        self.baseline()
        self.spend(0.30)
        self.audit(FULL - 28 * CENT, 40)

        self.assertEqual(self.audit(FULL - 30 * CENT, 41).status, "ok")
        self.spend(0.30, minute=42)
        self.assertEqual(self.audit(FULL - 60 * CENT, 80).status, "ok")

    def test_a_drop_still_short_at_the_next_audit_poisons_the_route(self):
        self.baseline()
        self.spend(0.30)
        self.audit(FULL - 28 * CENT, 40)

        verdict = self.audit(FULL - 28 * CENT, 41)

        self.assertEqual(verdict.status, "poisoned")
        self.assertIn("Console", api_credit.poisoned(self.ledger))

    def test_spend_before_the_baseline_is_not_judged(self):
        self.spend(5.0, minute=0)
        self.baseline(FULL - 500 * CENT, minute=40)

        self.assertEqual(self.audit(FULL - 500 * CENT, 80).status, "ok")

    def test_a_new_window_starts_a_new_baseline(self):
        self.baseline()
        self.spend(0.5)
        later = START + datetime.timedelta(days=1)

        verdict = api_audit.audit(self.ledger, later, END, FULL, at(40))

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


class JudgementTest(AuditCase):

    def test_a_request_in_flight_stops_even_the_first_reading(self):
        api_credit.reserve(self.ledger, at(1), MODEL, 1.0, "run", "k")

        verdict = self.audit(FULL, 2)

        self.assertEqual(verdict.status, "busy")
        self.assertIsNone(api_audit.load(self.ledger)["baseline"])

    def test_a_request_settled_after_the_reading_is_in_flight_to_it(self):
        self.baseline()
        api_credit.reserve(self.ledger, at(1), MODEL, 1.0, "run", "k")
        api_credit.record(self.ledger, at(3), MODEL, 0.5, "run",
                          settles="k")

        verdict = self.audit(FULL, 2)

        self.assertEqual(verdict.status, "busy")

    def test_the_refusal_names_the_audit_that_clears_it(self):
        for _ in range(api_audit.MAX_UNAUDITED):
            api_audit.note_unaudited(self.ledger)

        self.assertIn("bazel run //tools/agents:dashboard_lanes -- "
                      "console-balance audit", api_audit.refusal(self.ledger))
        self.assertIn("ok", api_audit.refusal(self.ledger))
        self.assertIn("baseline", api_audit.refusal(self.ledger))
        # The usual cause is no pause since the last run, not an orphan.
        self.assertIn("pause", api_audit.refusal(self.ledger))

    def test_the_docs_and_the_readme_name_the_same_hand_audit(self):
        command = api_audit.HAND_AUDIT
        with open(README["path"], encoding="utf-8") as f:
            paragraphs = [" ".join(p.split()) for p in f.read().split("\n\n")]
        refusing = [p for p in paragraphs if "ApiRoute.refusal()" in p]

        self.assertEqual(len(refusing), 1)
        self.assertIn(command, refusing[0])
        for doc in (api_audit.__doc__, api_credit.__doc__):
            self.assertIn(command, " ".join(doc.split()))

    def test_no_refusal_or_readme_names_a_command_no_target_runs(self):
        command = api_credit.HAND_READ
        sources = [api_credit.__file__, os.path.join(
            os.path.dirname(api_credit.__file__), "api_proxy.py"),
            README["path"]]

        self.assertEqual(command, "bazel run //tools/agents:dashboard_lanes "
                                  "-- console-balance read --record")
        for path in sources:
            with open(path, encoding="utf-8") as f:
                text = " ".join(f.read().split())
            self.assertNotIn("console_balance.py read", text, path)
        self.assertIn(command, " ".join(api_credit.__doc__.split()))

    def test_no_instruction_names_the_old_audit_or_a_shortened_read(self):
        with open(README["path"], encoding="utf-8") as f:
            readme = " ".join(f.read().split())
        with open(api_credit.__file__, encoding="utf-8") as f:
            source = " ".join(f.read().split())
        self.baseline()
        for _ in range(api_audit.MAX_UNAUDITED):
            api_audit.note_unaudited(self.ledger)
        refusal = " ".join(api_audit.refusal(self.ledger).split())

        for text in (source, refusal):
            self.assertNotIn("console_balance.py audit", text)
        # The README describes the tool (a bare mention is fine); it must not
        # tell to run it, as it did before F1218: `console_balance.py audit`
        # by hand, with or without the backticks.
        self.assertNotIn("`console_balance.py audit` by hand", readme)
        self.assertNotIn("console_balance.py audit by hand",
                         readme.replace("`", ""))
        for text in (readme, source):
            self.assertNotIn("python3 -I tools/agents/console_balance.py",
                             text)
        # A shortened name of the read is no command: strip the full one.
        self.assertNotIn("console-balance read --record", readme.replace(
            api_credit.HAND_READ, ""))

    def test_a_bound_total_that_is_not_a_number_is_an_error(self):
        with open(self.ledger + api_audit.AUDIT_SUFFIX, "w",
                  encoding="utf-8") as f:
            f.write('{"unaudited": 0, "short": false, "baseline": {'
                    '"left_micro": 1, "settled_micro": 0, '
                    '"bound_micro": "x", '
                    '"read_at": "2026-11-08T12:00:00Z", '
                    '"start": "2026-11-07T01:46:14Z"}}\n')

        with self.assertRaises(api_credit.CreditError):
            api_audit.load(self.ledger)

    def test_a_cost_row_settling_an_empty_id_is_not_a_crash(self):
        self.baseline()
        api_credit.reserve(self.ledger, at(1), MODEL, 1.0, "run", "")
        api_credit.record(self.ledger, at(3), MODEL, 0.5, "run",
                          settles="")

        self.assertEqual(self.audit(FULL, 2).status, "busy")

    def test_a_baseline_within_the_settle_time_is_not_taken(self):
        # Opus r8: a lagging baseline makes the next drop larger than the
        # ledger's cost, and poisons a ledger that is right. The first
        # audit after a run is where it happens.
        self.spend(0.30)

        first = self.audit(FULL, 2)
        second = self.audit(FULL - 30 * CENT, 40)

        self.assertEqual(first.status, "busy")
        self.assertEqual(second.status, "baseline")
        self.assertIsNone(api_credit.poisoned(self.ledger))

    def test_an_ok_audit_within_the_settle_time_is_not_taken(self):
        # Opus r7: a lagged reading as the baseline makes the next drop
        # larger than the ledger's cost.
        self.baseline()
        self.spend(0.30)

        verdict = self.audit(FULL - 30 * CENT, 2)

        self.assertEqual(verdict.status, "busy")
        self.assertEqual(api_audit.load(self.ledger)["baseline"]["read_at"],
                         api_credit.format_time(at(0)))
        self.assertEqual(self.audit(FULL - 30 * CENT, 40).status, "ok")

    def test_a_cost_after_the_reading_is_not_judged_against_it(self):
        self.baseline()
        self.spend(5.0, minute=5)

        verdict = self.audit(FULL, 2)

        # Not judged against it, and not quiet either: a row dated after
        # the reading keeps the ledger from being still before it.
        self.assertEqual(verdict.status, "busy")
        self.assertIn("the ledger spent $0.0000", verdict.text)
        self.assertIn("may lag: the baseline stays", verdict.text)

    def test_the_last_verdict_is_kept_and_named_in_the_refusal(self):
        for _ in range(api_audit.MAX_UNAUDITED):
            api_audit.note_unaudited(self.ledger)
        api_credit.reserve(self.ledger, at(1), MODEL, 1.0, "run", "k")
        self.audit(FULL, 2)

        self.assertIn("busy", api_audit.refusal(self.ledger))
        self.assertIn("a request is in flight",
                      api_audit.refusal(self.ledger))

    def test_a_refusal_before_any_audit_says_none_was_judged(self):
        for _ in range(api_audit.MAX_UNAUDITED):
            api_audit.note_unaudited(self.ledger)

        self.assertIn("no audit has judged", api_audit.refusal(self.ledger))

    def test_a_malformed_time_in_the_state_is_an_error_not_a_crash(self):
        with open(self.ledger + api_audit.AUDIT_SUFFIX, "w",
                  encoding="utf-8") as f:
            f.write('{"unaudited": 0, "short": false, "baseline": {'
                    '"left_micro": 1, "settled_micro": 0, '
                    '"read_at": "soon", "start": "x"}}\n')

        with self.assertRaises(api_credit.CreditError):
            api_audit.load(self.ledger)
        with self.assertRaises(api_credit.CreditError):
            self.audit(FULL, 1)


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

    def test_the_unread_limit_is_three_runs_at_the_run_limit(self):
        self.assertEqual(api_credit.UNREAD_MAX_MICRO,
                         api_audit.MAX_UNAUDITED * api_credit.RUN_MAX_MICRO)

    def test_the_margin_is_the_value_the_docs_state(self):
        # api_credit's docstring ("The margin"), tools/agents/README.md and
        # docs/plan/notes/f1169-run-cap.md state $54 unread and a $2.72
        # margin: $54 x 5% hidden mispricing plus two readings' cents. A
        # change to RUN_MAX_MICRO or MISPRICE fails here until they say so.
        self.assertEqual(api_credit.UNREAD_MAX_MICRO, 54_000_000)
        self.assertEqual(api_credit.MARGIN_MICRO, 2_720_000)


def main():
    rest = []
    for arg in sys.argv[1:]:
        if arg.startswith("readme="):
            README["path"] = arg[len("readme="):]
        else:
            rest.append(arg)
    unittest.main(argv=[sys.argv[0]] + rest)


if __name__ == "__main__":
    main()
