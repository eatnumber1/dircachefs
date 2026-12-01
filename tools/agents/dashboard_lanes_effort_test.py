# SPDX-License-Identifier: MIT
"""Fixture checks for the dashboard's independent effort sections."""

import io
import json
import os
import tempfile
import unittest

import dashboard_lanes


class EffortTest(unittest.TestCase):

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = tmp.name
        self.history = self.write("history.json", "[]")
        self.decisions = self.write("decisions.jsonl", "")
        self.roster = self.write(
            "roster.md", "| a | Hopper (foreman-9; tools) |\n"
            "| b | Erlang (foreman-20; tests) |\n")

    def write(self, name, text):
        path = os.path.join(self.root, name)
        with open(path, "w", encoding="utf-8") as stream:
            stream.write(text)
        return path

    def report(self, *extra):
        out, err = io.StringIO(), io.StringIO()
        code = dashboard_lanes.main(
            ["effort-report", "--since", "2026-11-27T08:00:00Z",
             "--until", "2026-11-29T12:00:00Z", "--pools-history",
             self.history, "--decisions-log", self.decisions,
             "--sessions", self.root, "--efforts", self.roster, *extra],
            stdout=out, stderr=err)
        self.assertEqual((code, err.getvalue()), (0, ""))
        return out.getvalue()

    def test_meter_reset_and_pool_without_window_readings(self):
        rows = [{"pool": "Claude week", "when": when, "used_pct": used,
                 "resets": None} for when, used in (
                     ("2026-11-27T09:00:00Z", 10),
                     ("2026-11-27T10:00:00Z", 30),
                     ("2026-11-28T10:00:00Z", 5),
                     ("2026-11-29T11:00:00Z", 25))]
        rows.append({"pool": "Empty pool", "when": "2026-11-20T00:00:00Z",
                     "used_pct": 90})
        self.write("history.json", json.dumps(rows))
        out = self.report()
        self.assertIn("1. Meter rise", out)
        self.assertIn("Claude week: measured 40.0 points", out)
        self.assertIn("Empty pool: unmeasurable: no readings", out)
        self.assertNotIn("Admission-charged", out)

    def test_decisions_review_per_pool_owner_kind_and_torn_line(self):
        rows = []
        for admitted, kind, pools in (
                (True, "job", ["Claude week", "Session"]),
                (False, "review", ["Claude week"]),
                (False, "review", ["Claude week"])):
            rows.append(json.dumps({
                "at": "2026-11-28T10:00:00Z", "admitted": admitted,
                "kind": kind, "owner": "Hopper",
                "reason": None if admitted else "over line",
                "pools": [{"name": name, "used_pct": 60,
                           "line": None, "limit": None} for name in pools]}))
        self.write("decisions.jsonl", "\n".join(rows) + '\n{"at":')
        out = self.report()
        self.assertIn("2. Admission decisions", out)
        self.assertIn("Claude week | Hopper | review: measured admitted=0 "
                      "refused=2; commonest refusals: over line (2)", out)
        self.assertIn("Session | Hopper | job: measured admitted=1 refused=0",
                      out)
        for note in ("1 invalid line skipped", "lower bound", "not starts",
                     "not cost", "judgments, not jobs", "dropped silently",
                     "2026-11-29 04:19 PST"):
            self.assertIn(note, out)

    def test_coordinator_spend_window_missing_file_and_torn_line(self):
        self.write("foreman-9.session.json.spend.jsonl", "\n".join(
            json.dumps({"at": at, "usd": usd}) for at, usd in (
                ("2026-11-26T00:00:00Z", 999),
                ("2026-11-28T00:00:00Z", 1.25),
                ("2026-11-29T12:00:00Z", 2.5),
                ("2026-11-30T00:00:00Z", 999))) + '\n{"at":')
        out = self.report()
        self.assertIn("3. Coordinators' draw", out)
        self.assertIn("hopper (foreman-9): measured $3.75", out)
        self.assertIn("erlang (foreman-20): unmeasurable: no spend file", out)
        for note in ("list price", "not meter points", "Main", "Brooks",
                     "Concierge", "russ's own Max use", "unattributed",
                     "drainer turns", "303f58f61"):
            self.assertIn(note, out)

    def test_missing_sources_are_not_zero(self):
        os.unlink(self.history)
        os.unlink(self.decisions)
        out = self.report()
        self.assertIn("history unavailable", out)
        self.assertIn("decisions unavailable", out)
        self.assertNotIn("measured $0", out)

    def test_invalid_window_is_an_operator_error(self):
        for extra in (["--since", "bad"],
                      ["--until", "2026-11-26T00:00:00Z"]):
            out, err = io.StringIO(), io.StringIO()
            code = dashboard_lanes.main(
                ["effort-report", "--since", "2026-11-27T08:00:00Z", *extra],
                stdout=out, stderr=err)
            self.assertEqual(code, 1)
            self.assertEqual(out.getvalue(), "")
            self.assertIn("effort report:", err.getvalue())

    def test_usage_and_help_return_through_injected_streams(self):
        for args, expected in (([], 2), (["--unknown"], 2), (["--help"], 0)):
            out, err = io.StringIO(), io.StringIO()
            code = dashboard_lanes.main(
                ["effort-report", *args], stdout=out, stderr=err)
            self.assertEqual(code, expected)
            stream = out if expected == 0 else err
            self.assertIn("usage: dashboard_lanes effort-report",
                          stream.getvalue())


if __name__ == "__main__":
    unittest.main()
