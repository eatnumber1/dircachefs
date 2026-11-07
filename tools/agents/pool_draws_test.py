# SPDX-License-Identifier: MIT
"""Tests for pool_draws: which step drew how many tokens from which pool,
and when, from the foreman runs' tokens.json."""

import datetime
import io
import json
import os
import tempfile
import unittest

import pool_draws

UTC = datetime.timezone.utc
NOW = datetime.datetime(2026, 11, 7, 20, 0, 0, tzinfo=UTC)


def stamp(hours_ago):
    return (NOW - datetime.timedelta(hours=hours_ago)).timestamp()


def session(model, total, seconds=60, **extra):
    found = {"role": "single", "name": "worker", "model": model,
             "usage": {"total_tokens": total, "cache_read_tokens": 0}, "duration_s": seconds}
    found.update(extra)
    return found


def run(root, name, sessions, ended_hours_ago, started_hours_ago=None):
    """A run directory: tokens.json ends it, usage.before starts it."""
    directory = os.path.join(root, name)
    os.makedirs(directory)
    path = os.path.join(directory, "tokens.json")
    with open(path, "w", encoding="utf-8") as f:
        json.dump({"sessions": sessions}, f)
    os.utime(path, (stamp(ended_hours_ago),) * 2)
    if started_hours_ago is not None:
        before = os.path.join(directory, "usage.before")
        with open(before, "w", encoding="utf-8") as f:
            f.write("")
        os.utime(before, (stamp(started_hours_ago),) * 2)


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

    def test_a_run_with_no_step_keeps_the_name_and_a_null_step(self):
        run(self.root, "sub-orchestrator-1d",
            [session("gemini-3.8-flash-high", 5)], 1, 2)

        draws = pool_draws.draws(self.root, NOW, hours=6)

        self.assertIsNone(draws[0]["step"])


class MainTest(unittest.TestCase):

    def test_it_prints_one_json_record_per_line(self):
        with tempfile.TemporaryDirectory() as tmp:
            run(tmp, "7.1", [session("gemini-3.8-flash-high", 5)], 1, 2)
            out = io.StringIO()

            code = pool_draws.main(["--runs", tmp, "--hours", "6"], out,
                                   io.StringIO(), now=NOW)

        self.assertEqual(code, 0)
        lines = out.getvalue().splitlines()
        self.assertEqual(json.loads(lines[0])["step"], "7.1")


if __name__ == "__main__":
    unittest.main()
