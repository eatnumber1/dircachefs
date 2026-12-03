# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests for quota_share: which pool a row draws, and a step's share of it."""

import unittest

import dashboard_lanes as lanes
import quota_share

# Window 0 ends at RESETS; window 1 is [2026-10-16T08:00Z, 2026-10-23T08:00Z).
RESETS = "2026-10-30T08:00:00Z"
OLD = "2026-10-18T12:00:00Z"
NEWER = "2026-10-25T12:00:00Z"


def row(agent, model, dispatched=None):
    found = {"agent": agent, "model": model}
    if dispatched is not None:
        found["dispatched"] = dispatched
    return found


def reading(when, pct):
    return {"when": when, "actual": pct}


class PoolOfTest(unittest.TestCase):

    def test_a_bare_claude_model_draws_the_claude_week(self):
        for model in ("claude-sonnet-5-5", "haiku", "opus",
                      "claude-sonnet-5-5+claude-haiku-5-5"):
            self.assertEqual(
                quota_share.pool_of(row("dcfs-implementer", model)),
                quota_share.CLAUDE_WEEK, model)

    def test_an_agy_row_draws_the_pool_of_its_model(self):
        self.assertEqual(quota_share.pool_of(row("agy", "gemini-3.8-flash")),
                         quota_share.GEMINI_WEEK)
        self.assertEqual(quota_share.pool_of(row("agy", "gemini-4-argon")),
                         quota_share.GEMINI_WEEK)
        self.assertEqual(quota_share.pool_of(row("agy", "claude-opus-5-5")),
                         quota_share.AGY_CLAUDE_WEEK)

    def test_gemini_models_draw_the_same_pool_at_every_date(self):
        for dispatched, pool in (
                ("2026-10-18", quota_share.GEMINI_WEEK),
                ("2026-11-04T23:59:59Z", quota_share.GEMINI_WEEK),
                ("2026-11-05", quota_share.GEMINI_WEEK),
                ("2026-11-16T12:00:00Z", quota_share.GEMINI_WEEK),
                ("", quota_share.GEMINI_WEEK)):
            self.assertEqual(quota_share.pool_of(
                row("agy", "gemini-4-argon-high", dispatched)), pool,
                dispatched)
        self.assertEqual(quota_share.pool_of(
            row("agy", "gemini-3.8-flash", "2026-10-18")),
            quota_share.GEMINI_WEEK)

    def test_a_go_model_draws_the_go_week(self):
        self.assertEqual(
            quota_share.pool_of(row("dcfs-mechanical",
                                    "opencode-go/glm#high")),
            quota_share.GO_WEEK)

    def test_openai_oauth_draws_the_chatgpt_plus_week(self):
        self.assertEqual(quota_share.pool_of(row(
            "dcfs-mechanical", "openai/gpt-6.1-sol#medium")),
            "ChatGPT Plus week")

    def test_an_api_run_draws_no_weekly_pool(self):
        # F1152: foreman's api backend writes the claude CLI's row (agent
        # claude-cli, the bare model that answered) with the requested
        # api/MODEL in its notes; the API credit paid for it, not the
        # Claude plan.
        found = row("claude-cli", "claude-opus-5-5")
        found["notes"] = ("foreman mode=single; worker=12; cost_usd=0.4; "
                          "requested=api/claude-opus-5-5")
        self.assertIsNone(quota_share.pool_of(found))
        found["notes"] = "foreman mode=single; requested=claude-opus-5-5"
        self.assertEqual(quota_share.pool_of(found), quota_share.CLAUDE_WEEK)

    def test_a_row_that_draws_no_weekly_pool_has_none(self):
        for agent, model in (
                ("dcfs-reviewer", "anthropic/claude-haiku-5-5#high"),
                ("dcfs-mechanical", "yubaba/qwen3.8-27b#medium"),
                ("general", "opencode/glm-5.3-flash-free#default"),
                ("general", "google/gemini-4-argon#medium"),
                ("agy", ""), ("", ""), ("agy", "unknown-model")):
            self.assertIsNone(quota_share.pool_of(row(agent, model)), model)


class PaidTest(unittest.TestCase):

    def test_the_report_columns_name_only_current_weekly_pools(self):
        self.assertEqual(quota_share.POOLS, (
            "Claude week", "Gemini week", "agy Claude/GPT week",
            "ChatGPT Plus week", "OpenCode Go week"))

    def test_a_paid_providers_use_is_named_by_it(self):
        self.assertEqual(quota_share.paid_label("google"), "paid:google")
        self.assertEqual(quota_share.PAID_PROVIDERS, ("anthropic", "google"))


class WindowTest(unittest.TestCase):

    def test_a_time_falls_in_the_window_that_ends_after_it(self):
        self.assertEqual(quota_share.window_of(NEWER, RESETS), 0)
        self.assertEqual(quota_share.window_of(OLD, RESETS), 1)

    def test_a_bare_date_is_utc(self):
        self.assertEqual(quota_share.window_of("2026-10-18", RESETS), 1)

    def test_a_time_with_an_offset_is_placed_by_its_utc_instant(self):
        # 09:30+02:00 is 07:30Z, before window 1 ends at 08:00Z on 10-23;
        # 05:30-03:00 is 08:30Z, after it.
        self.assertEqual(
            quota_share.window_of("2026-10-23T09:30:00+02:00", RESETS), 1)
        self.assertEqual(
            quota_share.window_of("2026-10-23T05:30:00-03:00", RESETS), 0)

    def test_a_time_that_is_not_one_has_no_window(self):
        for when in ("", "soon"):
            self.assertIsNone(quota_share.window_of(when, RESETS))

    def test_a_window_is_named_by_its_end(self):
        self.assertEqual(quota_share.window_end(RESETS, 1),
                         "2026-10-23T08:00:00Z")


class ConvertTest(unittest.TestCase):

    def test_a_step_gets_its_tokens_times_the_weeks_percent_per_token(self):
        # 2,000,000 tokens and a 40% peak: 20% per million.
        steps, windows = quota_share.convert(
            [("25.1", 600000, OLD), ("25.2", 1400000, OLD)], RESETS,
            [reading("2026-10-17T00:00:00Z", 10),
             reading("2026-10-22T00:00:00Z", 40)])
        self.assertAlmostEqual(steps["25.1"]["pct"], 12.0)
        self.assertAlmostEqual(steps["25.2"]["pct"], 28.0)
        self.assertEqual(windows, [{
            "index": 1, "resets": "2026-10-23T08:00:00Z", "peak_pct": 40,
            "tokens": 2000000, "pct_per_mtok": 20.0}])

    def test_the_windows_are_listed_oldest_first(self):
        _, windows = quota_share.convert(
            [("a", 1, NEWER), ("b", 1, OLD)], RESETS, [])
        self.assertEqual([w["index"] for w in windows], [1, 0])

    def test_a_week_without_a_reading_converts_nothing(self):
        steps, windows = quota_share.convert(
            [("25.1", 1000, OLD)], RESETS, [reading(NEWER, 5)])
        self.assertIsNone(steps["25.1"]["pct"])
        self.assertEqual(steps["25.1"]["unconverted"], 1)
        self.assertIsNone(windows[0]["peak_pct"])
        self.assertIsNone(windows[0]["pct_per_mtok"])

    def test_without_a_reset_time_nothing_converts(self):
        steps, windows = quota_share.convert(
            [("25.1", 1000, OLD)], None, [reading(OLD, 5)])
        self.assertEqual(steps["25.1"],
                         {"pct": None, "unconverted": 1, "week": None})
        self.assertEqual(windows, [])

    def test_a_row_without_tokens_or_a_time_is_counted_not_guessed(self):
        steps, _ = quota_share.convert(
            [("25.1", 1000000, OLD), ("25.1", None, OLD),
             ("25.1", 5, "never")], RESETS, [reading(OLD, 10)])
        self.assertAlmostEqual(steps["25.1"]["pct"], 10.0)
        self.assertEqual(steps["25.1"]["unconverted"], 2)

    def test_a_week_of_zero_tokens_is_not_divided(self):
        steps, windows = quota_share.convert(
            [("25.1", 0, OLD)], RESETS, [reading(OLD, 10)])
        self.assertIsNone(steps["25.1"]["pct"])
        self.assertIsNone(windows[0]["pct_per_mtok"])
        self.assertEqual(windows[0]["peak_pct"], 10)

    def test_a_row_without_tokens_still_has_its_week_and_window(self):
        steps, windows = quota_share.convert(
            [("25.1", None, OLD)], RESETS, [reading(OLD, 10)])
        self.assertEqual(steps["25.1"]["week"], 1)
        self.assertEqual(steps["25.1"]["unconverted"], 1)
        self.assertEqual(
            [(w["index"], w["tokens"], w["peak_pct"], w["pct_per_mtok"])
             for w in windows], [(1, 0, 10, None)])

    def test_a_step_is_in_the_newest_week_of_its_rows(self):
        steps, _ = quota_share.convert(
            [("25.1", 5, OLD), ("25.1", 5, NEWER)], RESETS, [])
        self.assertEqual(steps["25.1"]["week"], 0)

    def test_a_row_of_no_step_still_shares_the_week(self):
        steps, _ = quota_share.convert(
            [(None, 1000000, OLD), ("25.1", 1000000, OLD)], RESETS,
            [reading(OLD, 10)])
        self.assertAlmostEqual(steps["25.1"]["pct"], 5.0)
        self.assertNotIn(None, steps)


class JobPctTest(unittest.TestCase):

    def windows(self, readings):
        return quota_share.convert(
            [("25.1", 2000000, OLD)], RESETS, readings)[1]

    def test_a_job_is_its_tokens_times_its_weeks_percent_per_token(self):
        windows = self.windows([reading(OLD, 40)])
        # 2,000,000 tokens and a 40% peak: 20% per million.
        self.assertAlmostEqual(
            quota_share.job_pct(250000, OLD, RESETS, windows), 5.0)

    def test_it_is_the_figure_convert_gives_a_step(self):
        steps, windows = quota_share.convert(
            [("25.1", 600000, OLD), ("25.2", 1400000, OLD)], RESETS,
            [reading(OLD, 40)])
        self.assertAlmostEqual(
            quota_share.job_pct(600000, OLD, RESETS, windows),
            steps["25.1"]["pct"])

    def test_a_job_with_nothing_to_convert_by_has_none(self):
        windows = self.windows([reading(OLD, 40)])
        for tokens, when, resets in (
                (None, OLD, RESETS),
                (5, "never", RESETS),
                (5, OLD, None),
                (5, NEWER, RESETS)):
            self.assertIsNone(
                quota_share.job_pct(tokens, when, resets, windows),
                (tokens, when, resets))

    def test_a_week_without_a_reading_has_none(self):
        windows = self.windows([reading(NEWER, 40)])
        self.assertIsNone(quota_share.job_pct(5, OLD, RESETS, windows))


class WeeklyTest(unittest.TestCase):

    def weekly(self, placed, readings, merged):
        steps, windows = quota_share.convert(placed, RESETS, readings)
        return quota_share.weekly(steps, windows, merged)

    def test_the_mean_is_over_the_merged_steps_that_ended_in_the_week(self):
        weeks = self.weekly(
            [("a", 1000000, OLD), ("b", 3000000, OLD), ("c", 1000000, OLD)],
            [reading(OLD, 50)], ["a", "b"])
        # 10% per million: a is 10, b is 30; c did not merge.
        self.assertEqual((weeks[0]["measured"], weeks[0]["unmeasured"]), (2, 0))
        self.assertAlmostEqual(weeks[0]["mean_pct"], 20.0)

    def test_a_step_with_a_row_left_out_is_not_in_the_mean(self):
        weeks = self.weekly(
            [("a", 1000000, OLD), ("a", None, OLD), ("b", 1000000, OLD)],
            [reading(OLD, 20)], ["a", "b"])
        self.assertEqual((weeks[0]["measured"], weeks[0]["unmeasured"]), (1, 1))
        self.assertAlmostEqual(weeks[0]["mean_pct"], 10.0)

    def test_a_step_with_no_tokens_is_unmeasured_in_its_week(self):
        weeks = self.weekly(
            [("a", None, OLD), ("b", 1000000, OLD)], [reading(OLD, 20)],
            ["a", "b"])
        self.assertEqual((weeks[0]["measured"], weeks[0]["unmeasured"]), (1, 1))

    def test_a_week_with_no_step_has_no_mean(self):
        weeks = self.weekly([("a", 1000, OLD)], [reading(OLD, 20)], [])
        self.assertIsNone(weeks[0]["mean_pct"])
        self.assertEqual((weeks[0]["measured"], weeks[0]["unmeasured"]), (0, 0))

    def test_an_unread_week_counts_its_steps_as_unmeasured(self):
        weeks = self.weekly([("a", 1000, OLD)], [], ["a"])
        self.assertEqual((weeks[0]["measured"], weeks[0]["unmeasured"]), (0, 1))
        self.assertIsNone(weeks[0]["mean_pct"])


class TextTest(unittest.TestCase):

    def test_a_figure_has_a_decimal_or_two_digits_under_one(self):
        self.assertEqual(quota_share.number_text(12), "12.0")
        self.assertEqual(quota_share.number_text(1), "1.0")
        self.assertEqual(quota_share.number_text(0.0456), "0.046")
        self.assertEqual(quota_share.number_text(0.01), "0.01")

    def test_a_cell_says_unmeasured_or_what_was_left_out(self):
        self.assertEqual(quota_share.cell_text(
            {"pct": 12.0, "unconverted": 0}, "%"), "12.0%")
        self.assertEqual(quota_share.cell_text(
            {"pct": 12.0, "unconverted": 1}), "12.0 (+1 row unmeasured)")
        self.assertEqual(quota_share.cell_text(
            {"pct": 12.0, "unconverted": 2}), "12.0 (+2 rows unmeasured)")
        self.assertEqual(quota_share.cell_text(
            {"pct": None, "unconverted": 2}), "unmeasured")


if __name__ == "__main__":
    unittest.main()
