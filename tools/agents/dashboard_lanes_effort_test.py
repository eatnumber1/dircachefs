# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Fixture checks for the dashboard's independent effort sections."""

import io
import json
import os
import tempfile
import unittest

import dashboard_lanes

# The time Env.now gives: the end of the window when --until is omitted.
NOW = "2026-11-30T00:00:00Z"


class EffortTest(unittest.TestCase):
    """Exercise operator output rather than internal aggregation helpers."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = tmp.name
        self.history = self.write("history.json", "[]")
        self.decisions = self.write("decisions.jsonl", "")
        self.roster = self.write(
            "roster.md", "| a | Hopper (foreman-9; tools) |\n"
            "| b | Erlang (foreman-20; tests) |\n")
        # HOME and the clock come from the injected Env, not the process.
        self.env = dashboard_lanes.Env(
            dashboard_dir=self.root, lanes_root=self.root,
            agents_dir=self.root, proc_root=self.root,
            environ={"HOME": self.root}, now=lambda: NOW)

    def write(self, name, text):
        """Write one source fixture, returning its operator-facing path."""
        path = os.path.join(self.root, name)
        with open(path, "w", encoding="utf-8") as stream:
            stream.write(text)
        return path

    def report(self, *extra):
        """Invoke the public subcommand with isolated sources and a window."""
        return self.run_report(
            "--until", "2026-11-29T12:00:00Z", "--pools-history",
            self.history, "--decisions-log", self.decisions,
            "--sessions", self.root, "--efforts", self.roster, *extra)

    def run_report(self, *args):
        """Invoke the subcommand from --since on with the injected Env."""
        out, err = io.StringIO(), io.StringIO()
        code = dashboard_lanes.main(
            ["effort-report", "--since", "2026-11-27T08:00:00Z", *args],
            stdout=out, stderr=err, env=self.env)
        self.assertEqual((code, err.getvalue()), (0, ""))
        return out.getvalue()

    def test_invalid_history_record_names_affected_pool(self):
        self.write("history.json", json.dumps([
            None, {"pool": "Broken pool", "when": "bad", "used_pct": 40}]))
        self.assertIn(
            "Broken pool: unmeasurable: invalid history records",
            self.report().splitlines())

    def test_invalid_record_beside_valid_readings_names_the_pool(self):
        self.write("history.json", json.dumps([
            {"pool": "Mixed pool", "when": "2026-11-28T00:00:00Z",
             "used_pct": 10},
            {"pool": "Mixed pool", "when": "bad", "used_pct": 70},
            {"pool": "Mixed pool", "when": "2026-11-28T02:00:00Z",
             "used_pct": 50}]))
        lines = [line for line in self.report().splitlines()
                 if line.startswith("Mixed pool:")]
        self.assertEqual(
            lines, ["Mixed pool: unmeasurable: invalid history records"])

    def test_bad_reading_inside_the_window_names_the_pool(self):
        self.write("history.json", json.dumps([
            {"pool": "New pool", "when": "2026-11-28T00:00:00Z",
             "used_pct": 10},
            {"pool": "New pool", "when": "2026-11-28T01:00:00Z",
             "used_pct": 170},
            {"pool": "New pool", "when": "2026-11-28T02:00:00Z",
             "used_pct": 50}]))
        lines = [line for line in self.report().splitlines()
                 if line.startswith("New pool:")]
        self.assertEqual(
            lines, ["New pool: unmeasurable: invalid history records"])

    def test_bad_reading_outside_the_window_leaves_the_pool_measured(self):
        self.write("history.json", json.dumps([
            {"pool": "Old pool", "when": "2026-10-28T00:00:00Z",
             "used_pct": 170},
            {"pool": "Old pool", "when": "2026-11-28T00:00:00Z",
             "used_pct": 10},
            {"pool": "Old pool", "when": "2026-11-28T02:00:00Z",
             "used_pct": 50}]))
        lines = [line for line in self.report().splitlines()
                 if line.startswith("Old pool:")]
        self.assertEqual(lines, [
            "Old pool: measured 40.0 points (2 readings, "
            "2026-11-28T00:00:00+00:00 .. 2026-11-28T02:00:00+00:00)"])

    def test_one_invalid_history_row_is_counted_singular(self):
        self.write("history.json", json.dumps([
            {"pool": "Lone pool", "when": "bad", "used_pct": 40}]))
        lines = [line for line in self.report().splitlines()
                 if "invalid history row" in line]
        self.assertEqual(lines, ["1 invalid history row skipped."])

    def test_invalid_spend_is_not_measured_zero(self):
        self.write("foreman-9.session.json.spend.jsonl", json.dumps({
            "at": "2026-11-28T00:00:00Z", "usd": "bad"}))
        self.assertIn(
            "hopper (foreman-9): unmeasurable: no valid recorded turns; "
            "1 invalid line skipped", self.report().splitlines())

    def test_home_expands_all_source_overrides(self):
        self.write("history.json", json.dumps([
            {"pool": "Home pool", "when": when, "used_pct": used}
            for when, used in (("2026-11-28T00:00:00Z", 10),
                               ("2026-11-28T01:00:00Z", 50))]))
        self.write("foreman-9.session.json.spend.jsonl", json.dumps({
            "at": "2026-11-28T00:00:00Z", "usd": 1.25}))
        out = self.report(
            "--pools-history", "~/history.json",
            "--decisions-log", "~/decisions.jsonl",
            "--sessions", "~", "--efforts", "~/roster.md")
        self.assertIn(
            "Home pool: measured 40.0 points (2 readings, "
            "2026-11-28T00:00:00+00:00 .. 2026-11-28T01:00:00+00:00)",
            out.splitlines())
        self.assertIn("hopper (foreman-9): measured $1.25 list price "
                      "(1 recorded turn; 0 invalid lines skipped)",
                      out.splitlines())
        self.assertNotIn("decisions unavailable", out)

    def test_home_expands_the_default_paths(self):
        history_dir = os.path.join(self.root, ".cache", "dcfs-dashboard")
        decisions_dir = os.path.join(self.root, ".cache", "dcfs")
        os.makedirs(history_dir)
        os.makedirs(decisions_dir)
        with open(os.path.join(history_dir, "pools_history.json"), "w",
                  encoding="utf-8") as stream:
            stream.write(json.dumps([
                {"pool": "Home pool", "when": when, "used_pct": used}
                for when, used in (("2026-11-28T00:00:00Z", 10),
                                   ("2026-11-28T01:00:00Z", 50))]))
        with open(os.path.join(decisions_dir, "admission_decisions.jsonl"),
                  "w", encoding="utf-8") as stream:
            stream.write("")
        with open(os.path.join(decisions_dir,
                               "foreman-9.session.json.spend.jsonl"),
                  "w", encoding="utf-8") as stream:
            stream.write(json.dumps({"at": "2026-11-28T00:00:00Z",
                                     "usd": 2.5}))
        out = self.run_report("--until", "2026-11-29T12:00:00Z",
                              "--efforts", self.roster)
        self.assertIn(
            "Home pool: measured 40.0 points (2 readings, "
            "2026-11-28T00:00:00+00:00 .. 2026-11-28T01:00:00+00:00)",
            out.splitlines())
        self.assertNotIn("decisions unavailable", out)
        self.assertIn("hopper (foreman-9): measured $2.5 list price "
                      "(1 recorded turn; 0 invalid lines skipped)",
                      out.splitlines())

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
        self.assertIn(
            "Claude week: measured 40.0 points (4 readings, "
            "2026-11-27T09:00:00+00:00 .. 2026-11-29T11:00:00+00:00)",
            out.splitlines())
        self.assertIn("Empty pool: unmeasurable: no readings in the window",
                      out.splitlines())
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
        for line in (
                "Claude week | Hopper | review: measured admitted=0 "
                "refused=2; commonest refusals: over line (2)",
                "Session | Hopper | job: measured admitted=1 refused=0; "
                "commonest refusals: none",
                "1 invalid line skipped (including a torn last line)."):
            self.assertIn(line, out.splitlines())
        for note in ("lower bound", "not starts",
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
        self.assertIn("hopper (foreman-9): measured $3.75 list price "
                      "(2 recorded turns; 1 invalid line skipped)",
                      out.splitlines())
        self.assertIn("erlang (foreman-20): unmeasurable: no spend file",
                      out.splitlines())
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
                stdout=out, stderr=err, env=self.env)
            self.assertEqual(code, 1)
            self.assertEqual(out.getvalue(), "")
            self.assertIn("effort report:", err.getvalue())

    def test_omitted_until_defaults_to_now(self):
        out = self.run_report(
            "--pools-history", self.history, "--decisions-log",
            self.decisions, "--sessions", self.root, "--efforts", self.roster)
        self.assertEqual(
            out.splitlines()[0],
            "effort report 2026-11-27T08:00:00+00:00 .. "
            "2026-11-30T00:00:00+00:00")

    def test_omitted_until_reads_a_string_now(self):
        # Env.now may be a string as well as a callable.
        self.env = dashboard_lanes.Env(
            dashboard_dir=self.root, lanes_root=self.root,
            agents_dir=self.root, proc_root=self.root,
            environ={"HOME": self.root}, now=NOW)
        out = self.run_report(
            "--pools-history", self.history, "--decisions-log",
            self.decisions, "--sessions", self.root, "--efforts", self.roster)
        self.assertEqual(
            out.splitlines()[0],
            "effort report 2026-11-27T08:00:00+00:00 .. "
            "2026-11-30T00:00:00+00:00")

    def test_usage_and_help_return_through_injected_streams(self):
        for args, expected in (([], 2), (["--unknown"], 2), (["--help"], 0)):
            out, err = io.StringIO(), io.StringIO()
            code = dashboard_lanes.main(
                ["effort-report", *args], stdout=out, stderr=err,
                env=self.env)
            self.assertEqual(code, expected)
            stream = out if expected == 0 else err
            self.assertIn("usage: dashboard_lanes effort-report",
                          stream.getvalue())


if __name__ == "__main__":
    unittest.main()
