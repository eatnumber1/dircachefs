# SPDX-License-Identifier: MIT
"""Tests for api_credit.py: the spend of the monthly API credit, from the
cost each of our own API runs reported."""

import datetime
import io
import json
import os
import tempfile
import unittest

import api_credit

UTC = datetime.timezone.utc


def at(text):
    return datetime.datetime.strptime(
        text, "%Y-%m-%dT%H:%M:%SZ").replace(tzinfo=UTC)


class PeriodTest(unittest.TestCase):

    def test_the_period_starts_at_the_latest_seventh(self):
        start, end = api_credit.period(at("2026-11-07T17:00:00Z"))

        self.assertEqual(start, at("2026-11-07T00:00:00Z"))
        self.assertEqual(end, at("2026-12-07T00:00:00Z"))

    def test_before_the_seventh_the_period_began_last_month(self):
        start, end = api_credit.period(at("2026-11-06T23:59:59Z"))

        self.assertEqual(start, at("2026-10-07T00:00:00Z"))
        self.assertEqual(end, at("2026-11-07T00:00:00Z"))

    def test_the_period_crosses_the_year(self):
        start, end = api_credit.period(at("2026-12-20T00:00:00Z"))

        self.assertEqual(start, at("2026-12-07T00:00:00Z"))
        self.assertEqual(end, at("2027-01-07T00:00:00Z"))
        start, end = api_credit.period(at("2027-01-02T00:00:00Z"))
        self.assertEqual(start, at("2026-12-07T00:00:00Z"))


class SpentTest(unittest.TestCase):

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.ledger = os.path.join(self.dir.name, "ledger.jsonl")

    def write(self, *rows):
        with open(self.ledger, "w", encoding="utf-8") as out:
            for row in rows:
                out.write(row if isinstance(row, str)
                          else json.dumps(row) + "\n")

    def test_the_spend_is_the_costs_since_the_period_began(self):
        self.write({"when": "2026-11-06T23:00:00Z", "cost_usd": 9.0},
                   {"when": "2026-11-07T01:00:00Z", "cost_usd": 2.5},
                   {"when": "2026-11-08T01:00:00Z", "cost_usd": 1.5})

        self.assertAlmostEqual(
            api_credit.spent(self.ledger, at("2026-11-07T00:00:00Z"),
                             at("2026-12-07T00:00:00Z")), 4.0)

    def test_no_ledger_is_no_spend(self):
        self.assertEqual(api_credit.spent(
            self.ledger, at("2026-11-07T00:00:00Z"),
            at("2026-12-07T00:00:00Z")), 0.0)

    def test_a_row_that_is_not_a_cost_is_no_answer(self):
        for bad in ("not json\n",
                    json.dumps({"when": "2026-11-08T01:00:00Z"}) + "\n",
                    json.dumps({"when": "2026-11-08T01:00:00Z",
                                "cost_usd": "1.0"}) + "\n",
                    json.dumps({"when": "2026-11-08T01:00:00Z",
                                "cost_usd": -1}) + "\n"):
            self.write(bad)
            with self.assertRaises(api_credit.CreditError):
                api_credit.spent(self.ledger, at("2026-11-07T00:00:00Z"),
                                 at("2026-12-07T00:00:00Z"))

    def test_record_appends_one_row_per_run(self):
        api_credit.record(self.ledger, at("2026-11-08T01:00:00Z"),
                          "claude-opus-5-5", 1.25, "run-a")
        api_credit.record(self.ledger, at("2026-11-08T02:00:00Z"),
                          "claude-opus-5-5", 0.75, "run-b")

        self.assertAlmostEqual(
            api_credit.spent(self.ledger, at("2026-11-07T00:00:00Z"),
                             at("2026-12-07T00:00:00Z")), 2.0)
        with open(self.ledger, encoding="utf-8") as f:
            self.assertEqual(len(f.readlines()), 2)


class MainTest(unittest.TestCase):

    def run_main(self, ledger, *args, now="2026-11-20T00:00:00Z"):
        out, err = io.StringIO(), io.StringIO()
        code = api_credit.main(
            ["read", "--ledger", ledger, "--now", now] + list(args),
            stdout=out, stderr=err)
        return code, out.getvalue(), err.getvalue()

    def test_read_prints_the_percent_used_and_the_reset(self):
        with tempfile.TemporaryDirectory() as tmp:
            ledger = os.path.join(tmp, "l.jsonl")
            api_credit.record(ledger, at("2026-11-08T00:00:00Z"), "m", 50.0,
                              "r")

            code, out, _ = self.run_main(ledger, "--credit-usd", "200")

        self.assertEqual(code, 0)
        self.assertEqual(out, "month  25.0% used  resets 2026-12-07T00:00:00Z\n")

    def test_a_bad_ledger_exits_one_and_says_why(self):
        with tempfile.TemporaryDirectory() as tmp:
            ledger = os.path.join(tmp, "l.jsonl")
            with open(ledger, "w", encoding="utf-8") as out:
                out.write("garbage\n")

            code, out, err = self.run_main(ledger)

        self.assertEqual(code, 1)
        self.assertEqual(out, "")
        self.assertIn("api_credit:", err)

    def test_record_from_the_command_line(self):
        with tempfile.TemporaryDirectory() as tmp:
            ledger = os.path.join(tmp, "l.jsonl")
            out, err = io.StringIO(), io.StringIO()

            code = api_credit.main(
                ["record", "--ledger", ledger, "--model", "claude-opus-5-5",
                 "--cost-usd", "3.5", "--run", "r1",
                 "--now", "2026-11-08T00:00:00Z"], stdout=out, stderr=err)

            self.assertEqual(code, 0)
            self.assertAlmostEqual(api_credit.spent(
                ledger, at("2026-11-07T00:00:00Z"),
                at("2026-12-07T00:00:00Z")), 3.5)


if __name__ == "__main__":
    unittest.main()
