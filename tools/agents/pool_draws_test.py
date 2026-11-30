# SPDX-License-Identifier: MIT
"""Tests for pool_draws: which step drew how many tokens from which pool,
and when, from the foreman runs' tokens.json."""

import datetime
import io
import json
import os
import tempfile
import unittest
from unittest import mock

import cost_data
import foreman
import pool_draws

UTC = datetime.timezone.utc
NOW = datetime.datetime(2026, 11, 7, 20, 0, 0, tzinfo=UTC)


def stamp(hours_ago):
    return (NOW - datetime.timedelta(hours=hours_ago)).timestamp()


def session(model, total, seconds=60, **extra):
    found = {"role": "single", "name": "worker", "model": model,
             "usage": {"total_tokens": total, "cache_read_tokens": 0},
             "duration_s": seconds}
    found.update(extra)
    return found


def run(root, name, sessions, ended_hours_ago, started_hours_ago=None,
        coordinator=None):
    """A run directory: tokens.json ends it, usage.before starts it."""
    directory = os.path.join(root, name)
    os.makedirs(directory)
    path = os.path.join(directory, "tokens.json")
    body = {"sessions": sessions}
    if coordinator is not None:
        body["coordinator"] = coordinator
    with open(path, "w", encoding="utf-8") as f:
        json.dump(body, f)
    os.utime(path, (stamp(ended_hours_ago),) * 2)
    if started_hours_ago is not None:
        before = os.path.join(directory, "usage.before")
        with open(before, "w", encoding="utf-8") as f:
            f.write("")
        os.utime(before, (stamp(started_hours_ago),) * 2)


class AgentOfTest(unittest.TestCase):

    def test_the_pool_of_each_kind_of_session_record(self):
        # A record with no "backend" is every claude and agy session and
        # every file written before foreman recorded one: foreman reads it as
        # claude when it has a cost_usd, else agy.
        for model, extra, pool in (
                ("gemini-3-pro", {}, "Gemini week"),
                ("claude-sonnet-5-5", {"cost_usd": 1.0}, "Claude week"),
                ("claude-sonnet-5-5", {}, "agy Claude/GPT week"),
                ("opencode-go/glm-5", {"cost_usd": 1.0}, "OpenCode Go week"),
                ("opencode-go/glm-5",
                 {"cost_usd": 1.0, "backend": "opencode"},
                 "OpenCode Go week")):
            found = session(model, 1, **extra)

            self.assertEqual(
                cost_data.pool_label(pool_draws.agent_of(found), model),
                pool, (model, extra))

    def test_an_opencode_session_draws_the_go_pool(self):
        found = session("opencode-go/glm-5", 1, cost_usd=1.0,
                        backend="opencode")

        self.assertEqual(
            cost_data.pool_label(pool_draws.agent_of(found), found["model"]),
            "OpenCode Go week")


class DrawsTest(unittest.TestCase):

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.root = self.dir.name

    def test_a_run_is_one_draw_per_pool_with_its_step_and_times(self):
        run(self.root, "12.25-review-r2",
            [session("gemini-3.8-flash-high", 300),
             session("gemini-3.8-flash-high", 200)], 1, 2)

        draws = pool_draws.draws(self.root, NOW, hours=6)

        self.assertEqual(draws, [{
            "pool": "Gemini week", "run": "12.25-review-r2", "step": "12.25",
            "start": "2026-11-07T18:00:00Z", "end": "2026-11-07T19:00:00Z",
            "tokens": 500}])

    def test_a_run_that_names_its_coordinator_passes_it_on(self):
        # A draw names the coordinator whose job drew it.
        run(self.root, "k-a", [session("gemini-3.8-flash-high", 300)], 1, 2,
            coordinator="knuth")
        run(self.root, "k-b", [session("gemini-3.8-flash-high", 200)], 1, 2)

        draws = pool_draws.draws(self.root, NOW, hours=6)

        self.assertEqual([d.get("coordinator") for d in draws],
                         ["knuth", None])

    def test_gemini_runs_draw_the_same_pool_at_every_start_date(self):
        run(self.root, "before", [session("gemini-4-argon-high", 300)],
            99, 100)
        run(self.root, "after", [session("gemini-4-argon-high", 200)], 1, 2)

        draws = pool_draws.draws(self.root, NOW, hours=200)

        self.assertEqual({d["run"]: d["pool"] for d in draws},
                         {"before": "Gemini week", "after": "Gemini week"})

    def test_a_claude_session_draws_the_claude_pool(self):
        run(self.root, "3.1",
            [session("claude-opus-5-5", 90, cost_usd=1.0,
                     cache_creation_tokens=10)], 1, 2)

        draws = pool_draws.draws(self.root, NOW, hours=6)

        self.assertEqual([d["pool"] for d in draws], ["Claude week"])
        self.assertEqual(draws[0]["tokens"], 100)

    def test_the_start_falls_back_to_the_end_less_the_durations(self):
        run(self.root, "4.2", [session("gemini-3.8-flash-high", 5, 1800)], 1)

        draws = pool_draws.draws(self.root, NOW, hours=6)

        self.assertEqual(draws[0]["start"], "2026-11-07T18:30:00Z")

    def test_a_run_that_ended_before_the_window_is_left_out(self):
        run(self.root, "5.1", [session("gemini-3.8-flash-high", 5)], 7, 8)
        run(self.root, "5.2", [session("gemini-3.8-flash-high", 5)], 5, 6)

        draws = pool_draws.draws(self.root, NOW, hours=6)

        self.assertEqual([d["run"] for d in draws], ["5.2"])

    def test_a_free_model_and_a_broken_file_draw_nothing_and_are_noted(self):
        run(self.root, "6.1", [session("ollama-cloud/glm-5", 5)], 1, 2)
        os.makedirs(os.path.join(self.root, "6.2"))
        with open(os.path.join(self.root, "6.2", "tokens.json"), "w",
                  encoding="utf-8") as f:
            f.write("{")
        notes = []

        draws = pool_draws.draws(self.root, NOW, hours=6, notes=notes)

        self.assertEqual(draws, [])
        self.assertEqual(len(notes), 1)
        self.assertIn("6.2", notes[0])

    def test_a_file_of_another_shape_is_noted_and_the_rest_still_counts(self):
        run(self.root, "8.1", [session("gemini-3.8-flash-high", 5)], 1, 2)
        for name, body in (("8.2", "[]"), ("8.3", '{"sessions": {}}'),
                           ("8.4", '{"sessions": [7]}'),
                           ("8.5", '{"sessions": [{"usage": {}}]}')):
            os.makedirs(os.path.join(self.root, name))
            with open(os.path.join(self.root, name, "tokens.json"), "w",
                      encoding="utf-8") as f:
                f.write(body)
        notes = []

        draws = pool_draws.draws(self.root, NOW, hours=6, notes=notes)

        self.assertEqual([d["run"] for d in draws], ["8.1"])
        self.assertEqual(len(notes), 4)

    def test_a_session_with_no_token_count_is_noted_and_left_out(self):
        run(self.root, "9.1",
            [{"role": "single", "name": "w", "model": "gemini-3.8-flash-high",
              "usage": {"total_tokens": 5}}], 1, 2)
        notes = []

        draws = pool_draws.draws(self.root, NOW, hours=6, notes=notes)

        self.assertEqual(draws, [])
        self.assertEqual(len(notes), 1)
        self.assertIn("no token count", notes[0])

    def test_a_missing_runs_directory_is_no_draws_and_a_note(self):
        notes = []

        draws = pool_draws.draws(
            os.path.join(self.root, "absent"), NOW, hours=6, notes=notes)

        self.assertEqual(draws, [])
        self.assertEqual(len(notes), 1)
        self.assertIn("absent", notes[0])

    def test_the_draws_come_in_run_then_pool_order(self):
        run(self.root, "10.2", [session("gemini-3.8-flash-high", 5),
                                session("claude-opus-5-5", 7, cost_usd=1.0,
                                        cache_creation_tokens=0)], 1, 2)
        run(self.root, "10.1", [session("gemini-3.8-flash-high", 3)], 1, 2)

        draws = pool_draws.draws(self.root, NOW, hours=6)

        self.assertEqual([(d["run"], d["pool"]) for d in draws], [
            ("10.1", "Gemini week"), ("10.2", "Claude week"),
            ("10.2", "Gemini week")])

    def test_a_bug_in_the_pool_logic_is_not_swallowed(self):
        run(self.root, "11.1", [session("gemini-3.8-flash-high", 5)], 1, 2)

        with mock.patch.object(pool_draws.cost_data, "pool_label",
                               side_effect=RuntimeError("bug")):
            with self.assertRaises(RuntimeError):
                pool_draws.draws(self.root, NOW, hours=6)

    def test_an_unknown_backend_is_a_note_and_the_rest_still_counts(self):
        run(self.root, "12.1", [session("gemini-3.8-flash-high", 5)], 1, 2)
        run(self.root, "12.2", [session("gemini-3.8-flash-high", 5,
                                        backend="teleporter")], 1, 2)
        notes = []

        draws = pool_draws.draws(self.root, NOW, hours=6, notes=notes)

        self.assertEqual([d["run"] for d in draws], ["12.1"])
        self.assertEqual(len(notes), 1)
        self.assertIn("12.2", notes[0])

    def test_a_run_with_no_step_keeps_the_name_and_a_null_step(self):
        run(self.root, "sub-orchestrator-1d",
            [session("gemini-3.8-flash-high", 5)], 1, 2)

        draws = pool_draws.draws(self.root, NOW, hours=6)

        self.assertIsNone(draws[0]["step"])


class MainTest(unittest.TestCase):

    def run_main(self, tmp, argv):
        out, err = io.StringIO(), io.StringIO()
        code = pool_draws.main(["--runs", tmp] + argv, out, err, now=NOW)
        return code, out.getvalue(), err.getvalue()

    def test_it_prints_one_json_record_per_line(self):
        with tempfile.TemporaryDirectory() as tmp:
            run(tmp, "7.1", [session("gemini-3.8-flash-high", 5)], 1, 2)

            code, out, err = self.run_main(tmp, ["--hours", "6"])

        self.assertEqual((code, err), (0, ""))
        self.assertEqual(json.loads(out), {
            "pool": "Gemini week", "run": "7.1", "step": "7.1",
            "start": "2026-11-07T18:00:00Z", "end": "2026-11-07T19:00:00Z",
            "tokens": 5})

    def test_the_default_window_is_six_hours(self):
        with tempfile.TemporaryDirectory() as tmp:
            run(tmp, "7.2", [session("gemini-3.8-flash-high", 5)], 5, 6)
            run(tmp, "7.3", [session("gemini-3.8-flash-high", 5)], 7, 8)

            _, out, _ = self.run_main(tmp, [])

        self.assertEqual([json.loads(line)["run"]
                          for line in out.splitlines()], ["7.2"])

    def test_the_notes_go_to_stderr(self):
        with tempfile.TemporaryDirectory() as tmp:
            os.makedirs(os.path.join(tmp, "7.4"))
            with open(os.path.join(tmp, "7.4", "tokens.json"), "w",
                      encoding="utf-8") as f:
                f.write("[]")

            code, out, err = self.run_main(tmp, [])

        self.assertEqual((code, out), (0, ""))
        self.assertIn("pool_draws: ", err)
        self.assertIn("7.4", err)

    def test_the_effort_report_runs_from_here(self):
        # The draws parser would refuse the word and exit 2; the report's
        # own code for a bad time is 1, so the code proves the routing.
        out, err = io.StringIO(), io.StringIO()

        code = pool_draws.main(["effort-report", "--since", "not-a-time"],
                               out, err)

        self.assertEqual((code, out.getvalue()), (1, ""))
        self.assertIn("not a time", err.getvalue())


if __name__ == "__main__":
    unittest.main()
