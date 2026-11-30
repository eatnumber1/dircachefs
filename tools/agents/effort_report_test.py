# SPDX-License-Identifier: MIT
"""Tests for effort_report, run against fixtures (no live meters or logs)."""

import datetime
import io
import json
import os
import tempfile
import unittest

import effort_report

SINCE = "2026-11-27T08:00:00Z"
UNTIL = "2026-11-29T12:00:00Z"
LEDGER_HEADER = (
    "id\tdispatched\tstep\ttask_class\tagent\tmodel\teffort\ttokens\t"
    "duration_s\trounds\tblockers\tshoulds\tnits\tescapes\tverdict\tnotes\t"
    "input_tokens\toutput_tokens\tcache_read_tokens\tcache_creation_tokens\n")


def ms(text):
    """A window time as a turn log's millisecond stamp."""
    when = datetime.datetime.fromisoformat(text.replace("Z", "+00:00"))
    return int(when.timestamp() * 1000)


def step_event(stamp, reads):
    return json.dumps({"type": "step_finish", "timestamp": ms(stamp),
                       "part": {"tokens": {"cache": {"read": reads}}}}) + "\n"


class Fixture(unittest.TestCase):
    """A lane's records: every path a flag names, under one directory."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = tmp.name
        self.decisions = os.path.join(self.root, "decisions.jsonl")
        self.history = os.path.join(self.root, "pools_history.json")
        self.measurements = os.path.join(self.root, "cost_measurements.json")
        self.sessions = os.path.join(self.root, "sessions")
        self.runs = os.path.join(self.root, "foreman-runs")
        self.transcripts = os.path.join(self.root, "transcripts")
        self.ledger = os.path.join(self.root, "dispatch_ledger.tsv")
        self.pools = os.path.join(self.root, "pools.toml")
        os.mkdir(self.sessions)
        os.mkdir(self.transcripts)
        with open(self.pools, "w", encoding="utf-8") as f:
            f.write('[[pool]]\nname = "Claude week"\nkind = "weekly"\n'
                    'providers = ["claude"]\n\n'
                    '[[pool]]\nname = "Gemini week"\nkind = "weekly"\n'
                    'providers = ["agy"]\n')
        self.rate = 0.001

    def write(self, path, text, mtime=None):
        with open(path, "w", encoding="utf-8") as f:
            f.write(text)
        if mtime is not None:
            os.utime(path, (mtime, mtime))

    def write_history(self, rows):
        self.write(self.history, json.dumps(
            [{"pool": pool, "when": when, "used_pct": used,
              "resets": resets}
             for pool, when, used, resets in rows]))

    def write_measurements(self, samples, rates=None):
        self.write(self.measurements, json.dumps(
            {"version": 1,
             "rates": rates if rates is not None else
             {"Claude week": {"points_per_read": self.rate, "intervals": 3,
                              "unlogged_rise": 0.0}},
             "samples": samples}))

    def sample(self, points, observed, label="foreman-9"):
        return {"pool": "Claude week", "job_kind": "turn/cold",
                "points": points, "service_seconds": 60.0,
                "source": "%s turn at %s; %g points a read over 3 intervals"
                          % (label, observed, self.rate),
                "observed_at": observed,
                "read_at": "2026-11-29T12:00:00+00:00"}

    def window_history(self):
        self.write_history([
            # A reading before the window is not part of its rise.
            ("Claude week", "2026-11-26T10:00:00Z", 5.0,
             "2026-11-27T08:00:00Z"),
            ("Claude week", "2026-11-27T09:00:00Z", 10.0,
             "2026-11-27T08:00:00Z"),
            ("Claude week", "2026-11-27T10:00:00Z", 30.0,
             "2026-11-27T08:00:00Z"),
            # A drop is a reset: it adds nothing, and so does the rise of
            # the new window until the next reading.
            ("Claude week", "2026-11-28T10:00:00Z", 5.0,
             "2026-11-28T08:00:00Z"),
            ("Claude week", "2026-11-29T11:00:00Z", 25.0,
             "2026-11-28T08:00:00Z"),
            ("Gemini week", "2026-11-28T10:00:00Z", 50.0,
             "2026-11-28T09:00:00Z"),
            ("Gemini week", "2026-11-29T11:00:00Z", 60.0,
             "2026-11-28T09:00:00Z")])

    def window_samples(self):
        return [self.sample(99.0, "2026-11-26T10:00:00+00:00"),
                self.sample(12.0, "2026-11-28T10:30:00+00:00"),
                self.sample(7.0, "2026-11-29T12:30:00+00:00")]

    def write_session(self, label="Hopper", model="claude-sonnet-5-5"):
        state = os.path.join(self.sessions, label + ".session.json")
        self.write(state, json.dumps({"backend": "opencode",
                                      "model": model}))
        self.write(state + ".turns.jsonl",
                   step_event("2026-11-26T10:00:00Z", 999)
                   + step_event("2026-11-28T10:00:00Z", 3000)
                   + step_event("2026-11-28T11:00:00Z", 2000))

    def write_run(self, name="run-x", label="w1",
                  model="claude-sonnet-5-5"):
        directory = os.path.join(self.runs, name)
        os.makedirs(directory)
        tokens = os.path.join(directory, "tokens.json")
        self.write(tokens, json.dumps(
            {"coordinator": "Hopper", "coordinator_turn": "t1",
             "sessions": [{"name": label, "model": model,
                           "backend": "opencode",
                           "usage": {"cache_read_tokens": 2000},
                           "duration_s": 10.0}]}),
            mtime=ms("2026-11-28T11:00:00Z") / 1000)
        self.write(os.path.join(directory, label + ".jsonl"),
                   json.dumps({"type": "step_start",
                               "timestamp": ms("2026-11-28T10:30:00Z")}) + "\n"
                   + step_event("2026-11-28T11:00:00Z", 2000))

    def write_transcripts(self, name="main-1.jsonl"):
        self.write(os.path.join(self.transcripts, name), json.dumps(
            {"type": "assistant", "timestamp": "2026-11-28T10:00:00Z",
             "message": {"id": "m1",
                         "usage": {"cache_read_input_tokens": 5000}}}) + "\n",
            mtime=ms("2026-11-28T10:00:00Z") / 1000)

    def write_ledger(self, rows):
        self.write(self.ledger,
                   LEDGER_HEADER + "".join(
                       row + "\n" for row in rows))

    def ledger_row(self, dispatched="2026-11-28T10:00:00Z",
                   agent="dcfs-worker", model="claude-sonnet-5-5",
                   cache_read="10000"):
        columns = ["led-1", dispatched, "26.34", "worker", agent, model,
                   "high", "20000", "", "1", "0", "0", "0", "0", "merged",
                   "", "5000", "5000", cache_read, "0"]
        return "\t".join(columns)

    def report(self, *argv):
        out, err = io.StringIO(), io.StringIO()
        code = effort_report.main(
            ["--since", SINCE, "--until", UNTIL,
             "--decisions-log", self.decisions,
             "--pools-history", self.history,
             "--cost-measurements", self.measurements,
             "--sessions", self.sessions, "--runs", self.runs,
             "--main-transcripts", self.transcripts,
             "--dispatch-ledger", self.ledger, "--pools", self.pools,
             *argv], out, err)
        return code, out.getvalue(), err.getvalue()


class DecisionsTest(Fixture):

    def test_counts_decisions_and_drops_a_torn_last_line(self):
        good = (json.dumps({"at": "2026-11-28T10:00:00+00:00",
                            "admitted": True, "kind": "job",
                            "owner": "Hopper", "reason": None,
                            "pools": [{"name": "Claude week",
                                       "used_pct": 60.0, "line": 70.7,
                                       "limit": 70.7}]}) + "\n")
        refused = (json.dumps({"at": "2026-11-28T11:00:00+00:00",
                               "admitted": False, "kind": "turn",
                               "owner": "Hopper",
                               "reason": "Claude week is at 81.0%, over its "
                                         "line of 70.7%: refused; it opens "
                                         "about 2026-11-28T14:00Z",
                               "pools": [{"name": "Claude week",
                                          "used_pct": 81.0, "line": 70.7,
                                          "limit": 80.7}]}) + "\n")
        self.write(self.decisions, good + refused
                   + '{"admitted": true, "at": "2026-11-28T12:00:0')

        code, out, err = self.report()

        self.assertEqual((code, err), (0, ""))
        self.assertIn("1. Decisions", out)
        self.assertIn("a torn or corrupt line is dropped", out)
        self.assertIn("Hopper", out)
        self.assertIn("job", out)
        self.assertIn("turn", out)
        self.assertIn("Claude week", out)
        self.assertIn("Claude week is at 81.0%", out)
        # The torn last line is not a decision.
        self.assertNotIn("12:00:0", out.replace(
            "2026-11-29T12:00:00+00:00", ""))

    def test_a_log_that_cannot_be_read_is_said(self):
        code, out, err = self.report()

        self.assertEqual((code, err), (0, ""))
        self.assertIn("no decisions", out)
        self.assertIn("No such file or directory", out)

    def test_a_corrupt_line_is_dropped_and_counted(self):
        self.write(self.decisions,
                   json.dumps({"at": "2026-11-28T10:00:00+00:00",
                               "admitted": True, "kind": "job",
                               "owner": "Hopper", "reason": None,
                               "pools": []}) + "\n"
                   + "[1, 2\n"
                   + json.dumps({"at": "2026-11-28T11:00:00+00:00",
                                 "admitted": False, "kind": "job",
                                 "owner": "Erlang", "reason": "full",
                                 "pools": []}) + "\n")

        code, out, err = self.report()

        self.assertEqual((code, err), (0, ""))
        self.assertIn("one line dropped", out)
        self.assertIn("Hopper", out)
        self.assertIn("Erlang", out)


class RiseTest(Fixture):

    def test_the_rise_sums_the_increments_and_skips_a_reset(self):
        self.window_history()

        code, out, err = self.report()

        self.assertEqual((code, err), (0, ""))
        self.assertIn("2. Meter rise", out)
        self.assertIn("Claude week", out)
        self.assertIn("40.0", out)
        self.assertIn("Gemini week", out)
        self.assertIn("10.0", out)

    def test_a_pool_with_no_readings_in_the_window_is_not_listed(self):
        self.write_history([("Claude week", "2026-11-20T10:00:00Z", 5.0,
                             "2026-11-21T08:00:00Z")])

        code, out, err = self.report()

        self.assertEqual((code, err), (0, ""))
        self.assertIn("no readings in the window", out)
        self.assertNotIn("Claude week\n", out)


class ChargedTest(Fixture):

    def test_the_charged_share_and_a_pool_with_no_samples(self):
        self.window_history()
        self.write_measurements(self.window_samples())

        code, out, err = self.report()

        self.assertEqual((code, err), (0, ""))
        self.assertIn("3. Admission-charged share", out)
        self.assertIn("admission's measured turn/job charges", out)
        self.assertIn("12.0", out)
        self.assertIn("30.0%", out)
        # Gemini week has a rise and no samples: its whole rise is outside.
        self.assertIn("Gemini week", out)
        self.assertIn("whole rise is outside admission's record", out)


class OutsideTest(Fixture):

    def measured(self):
        self.window_history()
        self.write_measurements(self.window_samples())
        self.write_session()
        self.write_run()
        self.write_transcripts()
        self.write_ledger([self.ledger_row()])

    def test_every_named_source_is_priced(self):
        self.measured()

        code, out, err = self.report()

        self.assertEqual((code, err), (0, ""))
        self.assertIn("4. Outside admission, by source", out)
        self.assertIn("outside 28.0", out)
        # The coordinators' surviving turn logs: measured, and said to
        # overlap the charged record (not subtracted from it).
        self.assertIn("measured 5.0 points", out)
        self.assertIn("Hopper 5.0", out)
        self.assertIn("not subtracted", out)
        # The runs' stamped session logs: measured, subtracted.
        self.assertIn("foreman jobs (worker runs): measured 2.0 points",
                      out)
        # The ledger: estimated, and said to repeat the runs' jobs.
        self.assertIn("estimated 10.0 points", out)
        self.assertIn("repeats the runs", out)
        self.assertIn("Main: measured 5.0 points", out)
        self.assertIn("russ's own Max use: cannot be measured", out)
        # 28.0 outside, less the runs' 2.0 and Main's 5.0.
        self.assertIn("unattributed: 21.0", out)

    def test_sources_that_cannot_be_measured_are_said(self):
        self.window_history()
        self.write_measurements(self.window_samples())

        code, out, err = self.report()

        self.assertEqual((code, err), (0, ""))
        self.assertIn("outside 28.0", out)
        self.assertIn("cannot be measured: no turn log survives", out)
        self.assertIn("cannot be measured: no completed run", out)
        self.assertIn("cannot be measured: its transcripts cannot be read",
                      out)
        self.assertIn("no ledger rows", out)
        self.assertIn("unattributed: 28.0", out)

    def test_the_ledger_is_subtracted_where_no_run_survives(self):
        self.window_history()
        self.write_measurements(self.window_samples())
        self.write_ledger([self.ledger_row()])

        code, out, err = self.report()

        self.assertEqual((code, err), (0, ""))
        self.assertIn("estimated 10.0 points", out)
        # 28.0 outside, less the ledger's 10.0, floored at none.
        self.assertIn("unattributed: 18.0", out)

    def test_a_pool_with_no_fitted_rate_is_not_priced(self):
        self.window_history()
        self.write_measurements(self.window_samples())
        self.write_ledger([self.ledger_row(
            agent="agy", model="gemini-3-pro", cache_read="50000")])

        code, out, err = self.report()

        self.assertEqual((code, err), (0, ""))
        self.assertIn("50000 cache reads", out)
        self.assertIn("no fitted rate prices", out)
        self.assertIn("unattributed: 28.0", out)

    def test_a_shorter_window_is_a_parallel_window_on_the_same_reads(self):
        self.write_history([
            ("Claude week", "2026-11-27T09:00:00Z", 10.0,
             "2026-11-27T08:00:00Z"),
            ("Claude week", "2026-11-29T11:00:00Z", 25.0,
             "2026-11-27T08:00:00Z"),
            ("Claude session", "2026-11-27T09:00:00Z", 10.0, None),
            ("Claude session", "2026-11-29T11:00:00Z", 25.0, None)])
        self.write_measurements([])
        with open(self.pools, "w", encoding="utf-8") as f:
            f.write('[[pool]]\nname = "Claude week"\nkind = "weekly"\n'
                    'providers = ["claude"]\n\n'
                    '[[pool]]\nname = "Claude session"\nkind = "session"\n'
                    'providers = ["claude"]\n')

        code, out, err = self.report()

        self.assertEqual((code, err), (0, ""))
        self.assertIn("Claude session: outside 15.0", out)
        self.assertIn("parallel window on the same reads", out)


class ArgumentsTest(Fixture):

    def test_since_is_required(self):
        out, err = io.StringIO(), io.StringIO()
        code = effort_report.main(["--until", UNTIL], out, err)

        self.assertEqual(code, 2)

    def test_a_named_pools_file_that_is_missing_is_an_error(self):
        self.window_history()

        code, out, err = self.report("--pools", os.path.join(
            self.root, "no", "pools.toml"))

        self.assertEqual(code, 1)
        self.assertIn("no report", err)

    def test_the_report_names_its_window(self):
        self.window_history()

        code, out, err = self.report()

        self.assertEqual((code, err), (0, ""))
        self.assertIn("effort report 2026-11-27T08:00:00+00:00 .. "
                      "2026-11-29T12:00:00+00:00", out)


if __name__ == "__main__":
    unittest.main()
