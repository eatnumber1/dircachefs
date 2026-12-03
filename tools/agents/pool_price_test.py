# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests for pool_price: what one more unit of use costs in each pool now.

The unit is the pool-point: one percent of a weekly pool's allowance. The
fixture (testdata/pool_price/) is read at 2026-10-24T00:00Z. With 5 steps
queued, one merged each day and each Claude step drawing 10 points, the
Claude week (40% used, reset in 3 days) has 60 points left and will be asked
for 3 x 10 = 30 of them before it resets: a price of 30 / 60 = 0.5. Every
figure below is worked out from those by hand.
"""

import copy
import datetime
import io
import json
import os
import re
import shutil
import tempfile
import unittest

import cost_model
import pool_price

TESTDATA = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                        "testdata")
UTC = datetime.timezone.utc
NOW = datetime.datetime(2026, 10, 24, tzinfo=UTC)
DRAWN = {
    "Claude week": {"unit": "pct", "per_merged_step": 10.0},
    "Gemini week": {"unit": "pct", "per_merged_step": 4.0},
    "agy Claude/GPT week": {"unit": "pct", "per_merged_step": 5.0},
}
# 200 dollars over a 30-day period is 46.67 dollars a week for 100 points.
PP_PER_USD = 100 / (200 * 7 / 30)


def read(*parts):
    with open(os.path.join(TESTDATA, *parts), encoding="utf-8") as f:
        return f.read()


def fixture_pools():
    return json.loads(read("pool_price", "state.json"))["pools"]


def price(pools=None, now=NOW, queue_steps=5, merge_rate=1.0, drawn=DRAWN):
    return pool_price.price(
        fixture_pools() if pools is None else pools, now, queue_steps,
        merge_rate, copy.deepcopy(drawn))


def entry(result, label):
    found = [e for e in result["pools"] if e["label"] == label]
    assert len(found) == 1, (label, [e["label"] for e in result["pools"]])
    return found[0]


def with_pool(name, **changes):
    pools = fixture_pools()
    next(p for p in pools if p["name"] == name).update(changes)
    return pools


class PriceTest(unittest.TestCase):

    def test_the_price_is_the_share_of_the_pool_the_demand_will_take(self):
        result = price()
        claude = entry(result, "Claude week")
        self.assertAlmostEqual(claude["price"], 0.5)
        self.assertAlmostEqual(claude["remaining_pct"], 60)
        self.assertAlmostEqual(claude["days_to_reset"], 3)
        self.assertAlmostEqual(claude["steps_by_reset"], 3)
        self.assertAlmostEqual(claude["demand_pct"], 30)
        self.assertEqual(claude["unit"], "pp per pp")
        # A week away the whole queue (5 steps of 4 points) is asked for.
        gemini = entry(result, "Gemini week")
        self.assertAlmostEqual(gemini["steps_by_reset"], 5)
        self.assertAlmostEqual(gemini["price"], 20 / 70)

    def test_a_pool_that_will_run_dry_prices_at_the_paid_replacement(self):
        pools = with_pool("Claude week", used_pct=80)
        claude = entry(price(pools), "Claude week")
        # 30 points asked for, 20 left: never above what the paid API costs.
        self.assertAlmostEqual(claude["price"], 1.0)
        self.assertAlmostEqual(claude["load"], 1.5)

    def test_the_price_falls_to_zero_at_the_reset(self):
        resets = datetime.datetime(2026, 10, 27, tzinfo=UTC)
        prices = [
            entry(price(now=resets - datetime.timedelta(hours=h)),
                  "Claude week")["price"] for h in (72, 24, 6, 1, 0)]
        self.assertAlmostEqual(prices[2], 2.5 / 60)
        self.assertEqual(prices, sorted(prices, reverse=True))
        self.assertEqual(prices[-1], 0.0)

    def test_a_reading_of_a_window_that_has_reset_is_priced_zero(self):
        later = datetime.datetime(2026, 10, 27, 1, tzinfo=UTC)
        claude = entry(price(now=later), "Claude week")
        self.assertEqual(claude["price"], 0.0)
        self.assertIn("reset", claude["reason"])

    def test_an_exhausted_pool_is_priced_as_the_replacement_and_says_so(self):
        agy = entry(price(), "agy Claude/GPT week")
        self.assertEqual(agy["price"], 1.0)
        self.assertEqual(agy["status"], "exhausted")
        self.assertEqual(agy["remaining_pct"], 0)

    def test_a_pool_no_merged_step_drew_has_no_demand(self):
        go = entry(price(), "OpenCode Go week")
        self.assertEqual(go["price"], 0.0)
        self.assertEqual(go["pct_per_merged_step"], 0.0)

    def test_without_a_queue_or_merges_nothing_will_be_asked_for(self):
        for kwargs in ({"queue_steps": 0}, {"merge_rate": 0.0}):
            self.assertEqual(
                entry(price(**kwargs), "Claude week")["price"], 0.0, kwargs)

    def test_a_cost_that_was_not_measured_is_an_unmeasured_price(self):
        drawn = copy.deepcopy(DRAWN)
        drawn["Claude week"]["per_merged_step"] = None
        claude = entry(price(drawn=drawn), "Claude week")
        self.assertIsNone(claude["price"])
        self.assertIn("per merged step", claude["reason"])
        self.assertIsNone(claude["demand_pct"])

    def test_a_pool_with_no_reading_has_no_price(self):
        pools = with_pool("Gemini week", used_pct=None)
        gemini = entry(price(pools), "Gemini week")
        self.assertIsNone(gemini["price"])
        self.assertIn("reading", gemini["reason"])

    def test_a_queue_that_could_not_be_read_prices_nothing(self):
        result = price(queue_steps=None)
        self.assertIsNone(entry(result, "Claude week")["price"])
        self.assertIn("queue", entry(result, "Claude week")["reason"])
        # The paid price does not depend on demand.
        self.assertIsNotNone(entry(result, "paid:anthropic")["price"])

    def test_a_pool_without_cost_data_is_unmeasured_not_free(self):
        monthly = entry(price(), "OpenCode Go")
        self.assertIsNone(monthly["price"])
        self.assertIn("no weekly cost data", monthly["reason"])

    def test_a_pool_that_only_caps_use_carries_no_price(self):
        labels = {e["label"] for e in price()["pools"]}
        self.assertNotIn("Claude session", labels)
        self.assertNotIn("OpenCode free tier", labels)

    def test_a_paused_pool_keeps_its_price_and_its_status(self):
        pools = with_pool("Claude week", status="paused")
        claude = entry(price(pools), "Claude week")
        self.assertEqual(claude["status"], "paused")
        self.assertAlmostEqual(claude["price"], 0.5)


class PaidPriceTest(unittest.TestCase):

    def test_a_dollar_costs_the_credits_weekly_rate_in_points(self):
        result = price()
        anthropic = entry(result, "paid:anthropic")
        self.assertAlmostEqual(anthropic["price"], PP_PER_USD)
        self.assertEqual(anthropic["unit"], "pp per usd")
        self.assertAlmostEqual(anthropic["remaining_usd"], 50.0)
        self.assertEqual(anthropic["status"], "paused")
        self.assertAlmostEqual(result["exchange"]["pp_per_usd"], PP_PER_USD)
        self.assertEqual(result["exchange"]["pool"], "Anthropic credit")
        self.assertAlmostEqual(result["exchange"]["weekly_usd"], 200 * 7 / 30)

    def test_the_paid_price_does_not_follow_demand_or_the_reset(self):
        near = datetime.datetime(2026, 11, 6, 23, tzinfo=UTC)
        for kwargs in ({"queue_steps": 0}, {"merge_rate": 0.0}, {"now": near}):
            self.assertAlmostEqual(
                entry(price(**kwargs), "paid:anthropic")["price"], PP_PER_USD,
                kwargs)

    def test_a_balance_pool_shows_what_is_left_and_the_same_rate(self):
        pools = fixture_pools() + [{
            "name": "DeepSeek credit", "kind": "credit",
            "meter": "deepseek_balance", "status": "ok", "used_pct": None,
            "resets": None, "provider": "deepseek", "unit": "$",
            "used_usd": None, "ceiling_usd": None, "balance_usd": 49.25,
            "window_start": None, "read_at": "2026-10-24T00:00:00Z"}]
        result = price(pools)
        deepseek = entry(result, "paid:deepseek")
        self.assertAlmostEqual(deepseek["remaining_usd"], 49.25)
        self.assertAlmostEqual(deepseek["price"], PP_PER_USD)
        self.assertEqual(deepseek["status"], "ok")
        self.assertEqual(result["exchange"]["pool"], "Anthropic credit")
        self.assertIn("$49.25", pool_price.render_text(result))

    def test_the_google_key_is_priced_at_the_same_rate(self):
        google = entry(price(), "paid:google")
        self.assertAlmostEqual(google["price"], PP_PER_USD)
        self.assertEqual(google["unit"], "pp per usd")
        self.assertIn("no pool", google["reason"])

    def test_without_a_credit_pool_dollars_have_no_rate(self):
        pools = [p for p in fixture_pools() if p["kind"] != "credit"]
        result = price(pools)
        self.assertIsNone(result["exchange"]["pp_per_usd"])
        for label in ("paid:anthropic", "paid:google"):
            self.assertIsNone(entry(result, label)["price"], label)

    def test_a_credit_whose_period_ends_before_it_begins_gives_no_rate(self):
        pools = with_pool("Anthropic credit", resets="2026-10-01T00:00:00Z")
        self.assertIsNone(price(pools)["exchange"]["pp_per_usd"])

    def test_a_credit_without_a_period_gives_no_rate(self):
        pools = with_pool("Anthropic credit", window_start=None)
        self.assertIsNone(price(pools)["exchange"]["pp_per_usd"])


class TextTest(unittest.TestCase):

    def test_the_table_says_what_has_no_price_or_no_rate(self):
        pools = [p for p in fixture_pools() if p["kind"] != "credit"]
        text = pool_price.render_text(price(pools))
        self.assertIn("exchange rate: unmeasured", text)
        paid = next(line for line in text.splitlines()
                    if line.startswith("paid:google"))
        self.assertIn("unmeasured", paid)
        go = next(line for line in text.splitlines()
                  if re.match(r"OpenCode Go\s{2}", line))
        self.assertIn("no weekly cost data", go)

    def test_the_table_has_the_dollars_left_of_a_credit(self):
        text = pool_price.render_text(price())
        credit = next(line for line in text.splitlines()
                      if line.startswith("paid:anthropic"))
        self.assertIn("2.14/$", credit)
        self.assertIn("$50.00", credit)

    def test_a_credit_with_no_spend_reading_has_no_dollars_left(self):
        pools = with_pool("Anthropic credit", used_usd=None)
        credit = entry(price(pools), "paid:anthropic")
        self.assertIsNone(credit["remaining_usd"])
        self.assertIn(" -", next(
            line for line in pool_price.render_text(price(pools)).splitlines()
            if line.startswith("paid:anthropic")))

    def test_an_unknown_queue_is_said_in_the_forecast(self):
        text = pool_price.render_text(price(queue_steps=None))
        self.assertIn("forecast: unknown queue steps left", text)


class QueueTest(unittest.TestCase):

    def test_the_steps_left_are_those_of_the_items_not_done(self):
        # A range counts its steps, an item with no status word counts, and
        # an item that names no step counts as one.
        self.assertEqual(
            pool_price.queue_steps_left(read("pool_price", "README.md")), 5)

    def test_a_queue_that_is_all_done_has_no_steps_left(self):
        self.assertEqual(pool_price.queue_steps_left(
            "## Queue\n\n0. 25.1 a step. Done 2026-10-01.\n"), 0)

    def test_a_plan_without_a_queue_has_no_count(self):
        self.assertIsNone(pool_price.queue_steps_left("# Plan\n"))


class CommandTest(unittest.TestCase):
    """`cost_model.py price` over the cost_model fixtures: two steps merged in
    the 7 days before NOW, so 2/7 of a step a day."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.home = tmp.name
        self.root = os.path.join(tmp.name, "repo")
        plan = os.path.join(self.root, "docs", "plan")
        os.makedirs(plan)
        data = os.path.join(TESTDATA, "cost_model")
        shutil.copytree(os.path.join(data, "review-findings"),
                        os.path.join(plan, "review-findings"))
        shutil.copy(os.path.join(TESTDATA, "pool_price", "README.md"), plan)
        shutil.copytree(os.path.join(data, "runs"), os.path.join(
            self.home, ".cache", "dcfs", "foreman-runs"))
        self.dash = os.path.join(self.home, "dash")
        os.makedirs(self.dash)
        for name in ("budget.json", "pools_history.json"):
            shutil.copy(os.path.join(data, name), self.dash)
        shutil.copy(os.path.join(data, "dispatch-ledger.tsv"),
                    os.path.join(self.dash, "dispatch_ledger.tsv"))
        shutil.copy(os.path.join(TESTDATA, "pool_price", "state.json"),
                    self.dash)
        self.environ = {"HOME": self.home, "DCFS_DASHBOARD_DIR": self.dash}

    def run_main(self, *argv):
        out, err = io.StringIO(), io.StringIO()
        code = cost_model.main(["price", "--root", self.root, *argv],
                               stdout=out, stderr=err, environ=self.environ,
                               clock=lambda: NOW)
        return code, out.getvalue(), err.getvalue()

    def test_the_price_follows_the_measured_cost_and_the_queue(self):
        code, out, err = self.run_main("--json")
        self.assertEqual((code, err), (0, ""))
        result = json.loads(out)
        self.assertEqual(result["forecast"]["queue_steps"], 5)
        self.assertAlmostEqual(result["forecast"]["merge_rate"], 2 / 7)
        # 18 points a merged step on the Claude week: 2/7 x 3 x 18 of 60.
        self.assertAlmostEqual(entry(result, "Claude week")["price"],
                               2 / 7 * 3 * 18 / 60)
        # 15 points a step on the Gemini week: 2 steps x 15 of 70.
        self.assertAlmostEqual(entry(result, "Gemini week")["price"],
                               2 * 15 / 70)

    def test_the_default_output_is_a_table_with_the_exchange_rate(self):
        code, out, _ = self.run_main()
        self.assertEqual(code, 0)
        lines = out.splitlines()
        header = next(line for line in lines if line.startswith("Pool"))
        for column in ("Price", "Left", "Reset in", "Demand"):
            self.assertIn(column, header)
        self.assertTrue(any(line.startswith("Claude week") and "0.26" in line
                            for line in lines))
        self.assertTrue(any("2.14 points per dollar" in line
                            for line in lines))

    def test_a_state_file_can_be_named(self):
        path = os.path.join(self.dash, "elsewhere.json")
        os.rename(os.path.join(self.dash, "state.json"), path)
        code, out, _ = self.run_main("--state", path, "--json")
        self.assertEqual(code, 0)
        self.assertIn("pools", json.loads(out))

    def test_without_a_state_file_it_says_to_refresh(self):
        os.remove(os.path.join(self.dash, "state.json"))
        code, out, err = self.run_main()
        self.assertEqual(code, 2)
        self.assertIn("dashboard.py refresh", err)
        self.assertEqual(out, "")

    def test_a_days_count_that_is_not_positive_is_a_usage_error(self):
        code, _, err = self.run_main("--days", "0")
        self.assertEqual(code, 2)
        self.assertIn("--days", err)

    def test_a_step_whose_jobs_predate_the_window_is_not_a_recent_merge(self):
        # The ledger records dispatch times, not merge times: a merged step
        # whose jobs were all dispatched before the window is not counted.
        path = os.path.join(self.dash, "dispatch_ledger.tsv")
        with open(path, encoding="utf-8") as f:
            header = f.readline().rstrip("\n").split("\t")
        row = dict.fromkeys(header, "")
        row.update(id="old", dispatched="2026-10-01T09:00:00Z", step="25.9",
                   agent="dcfs-mechanical", model="claude-sonnet-5-5",
                   tokens="1000", verdict="merged")
        with open(path, "a", encoding="utf-8") as f:
            f.write("\t".join(row[c] for c in header) + "\n")
        code, out, _ = self.run_main("--json")
        self.assertEqual(code, 0)
        self.assertAlmostEqual(json.loads(out)["forecast"]["merge_rate"],
                               2 / 7)

    def test_a_plan_that_cannot_be_read_is_said_and_prices_nothing(self):
        os.remove(os.path.join(self.root, "docs", "plan", "README.md"))
        code, out, _ = self.run_main("--json")
        self.assertEqual(code, 0)
        result = json.loads(out)
        self.assertIsNone(entry(result, "Claude week")["price"])
        self.assertTrue(any("queue could not be read" in note
                            for note in result["notes"]))

    def test_a_window_with_no_merged_step_forecasts_no_demand(self):
        code, out, _ = self.run_main("--json", "--days", "0.5")
        self.assertEqual(code, 0)
        result = json.loads(out)
        self.assertEqual(result["forecast"]["merge_rate"], 0)
        self.assertEqual(entry(result, "Claude week")["price"], 0.0)
        self.assertTrue(any("no step merged" in note
                            for note in result["notes"]))

    def test_a_state_file_that_is_not_json_is_a_usage_error(self):
        with open(os.path.join(self.dash, "state.json"), "w",
                  encoding="utf-8") as f:
            f.write("{")
        code, out, err = self.run_main()
        self.assertEqual(code, 2)
        self.assertIn("cost_model:", err)

    def test_a_plan_without_a_queue_is_said_and_prices_nothing(self):
        with open(os.path.join(self.root, "docs", "plan", "README.md"), "w",
                  encoding="utf-8") as f:
            f.write("# Plan\n")
        code, out, _ = self.run_main("--json")
        self.assertEqual(code, 0)
        result = json.loads(out)
        self.assertIsNone(result["forecast"]["queue_steps"])
        self.assertIsNone(entry(result, "Claude week")["price"])
        self.assertTrue(any("Queue" in note for note in result["notes"]))


if __name__ == "__main__":
    unittest.main()
