# SPDX-License-Identifier: MIT
"""Tests for pick_cost.py: the choice among a role's available entries.

Every figure is worked out by hand. An entry costs `price x per_merge` pool
points a merged step, plus `penalty` for each tier below the best available
tier.
"""

import unittest

import pick_cost


def candidate(entry, tier, price, per_merge, **extra):
    """A candidate whose cost figures are the given ones."""
    facts = {"pool": "Some week", "price": price, "per_merge": per_merge}
    facts.update(extra)
    return pick_cost.Candidate(entry, tier, facts)


def row_of(choice, entry):
    return next(r for r in choice.rows if r["entry"] == entry)


class SameTierTest(unittest.TestCase):

    def test_a_cheap_expiring_pool_beats_a_scarce_one(self):
        choice = pick_cost.choose([
            candidate("scarce/a", 0, 1.0, 3.0),
            candidate("expiring/b", 0, 0.0, 3.0)], 2.0)
        self.assertEqual(choice.entry, "expiring/b")
        self.assertIn("lowest total", choice.why)

    def test_the_total_is_price_times_the_cost_of_a_merged_step(self):
        choice = pick_cost.choose([
            candidate("a", 0, 0.5, 3.0), candidate("b", 0, 0.25, 4.0)], 2.0)
        self.assertAlmostEqual(row_of(choice, "a")["cost"], 1.5)
        self.assertAlmostEqual(row_of(choice, "b")["cost"], 1.0)
        self.assertEqual(choice.entry, "b")

    def test_equal_totals_keep_the_chain_order(self):
        choice = pick_cost.choose([
            candidate("a", 0, 0.5, 2.0), candidate("b", 0, 0.25, 4.0)], 2.0)
        self.assertEqual(choice.entry, "a")

    def test_the_first_entry_wins_when_nothing_is_cheaper(self):
        choice = pick_cost.choose([
            candidate("a", 0, 0.0, 3.0), candidate("b", 0, 1.0, 3.0)], 2.0)
        self.assertEqual(choice.entry, "a")


class TierTest(unittest.TestCase):

    def pair(self, top_price):
        """A tier-0 entry at `top_price` of 3 points a merge, against a tier-1
        entry that is free: it costs the penalty of 2 points alone."""
        return pick_cost.choose([
            candidate("top", 0, top_price, 3.0),
            candidate("lower", 1, 0.0, 3.0)], 2.0)

    def test_a_lower_tier_wins_when_the_price_gap_exceeds_the_penalty(self):
        # The top entry costs 3 points, the lower one 0 + 2.
        choice = self.pair(1.0)
        self.assertEqual(choice.entry, "lower")
        self.assertAlmostEqual(row_of(choice, "lower")["penalty"], 2.0)
        self.assertAlmostEqual(row_of(choice, "lower")["total"], 2.0)

    def test_a_lower_tier_loses_when_the_gap_is_less_than_the_penalty(self):
        # The top entry costs 1.8 points against the lower one's 2.
        self.assertEqual(self.pair(0.6).entry, "top")

    def test_a_lower_tier_loses_a_tie_to_the_better_fit(self):
        # 2 points against 0 + 2.
        self.assertEqual(self.pair(2 / 3).entry, "top")

    def test_the_penalty_is_per_tier_below_the_best_available(self):
        choice = pick_cost.choose([
            candidate("t0", 0, 1.0, 3.0), candidate("t2", 2, 0.0, 3.0)], 2.0)
        self.assertAlmostEqual(row_of(choice, "t2")["penalty"], 4.0)
        self.assertEqual(choice.entry, "t0")

    def test_tiers_count_from_the_best_entry_that_is_available(self):
        # Tier 0 is blocked and not offered: tier 1 is then the best tier and
        # carries no penalty.
        choice = pick_cost.choose([
            candidate("a", 1, 1.0, 3.0), candidate("b", 1, 0.0, 3.0),
            candidate("c", 2, 0.0, 3.0)], 2.0)
        self.assertEqual(row_of(choice, "a")["penalty"], 0)
        self.assertAlmostEqual(row_of(choice, "c")["penalty"], 2.0)
        self.assertEqual(choice.entry, "b")


class UnmeasuredTest(unittest.TestCase):

    def test_an_entry_with_no_price_keeps_its_place_in_the_order(self):
        choice = pick_cost.choose([
            candidate("a", 0, None, 3.0, price_why="no meter reading"),
            candidate("b", 0, 0.0, 3.0)], 2.0)
        self.assertEqual(choice.entry, "a")
        self.assertIsNone(row_of(choice, "a")["cost"])
        self.assertIn("no meter reading", row_of(choice, "a")["note"])
        self.assertIn("chain order", choice.why)

    def test_an_entry_with_no_cost_per_merge_keeps_its_place_too(self):
        choice = pick_cost.choose([
            candidate("a", 0, 0.5, None, per_merge_why="no merged step"),
            candidate("b", 0, 0.0, 3.0)], 2.0)
        self.assertEqual(choice.entry, "a")
        self.assertIn("no merged step", row_of(choice, "a")["note"])

    def test_an_unmeasured_entry_is_not_displaced_by_a_later_one(self):
        choice = pick_cost.choose([
            candidate("a", 0, None, None), candidate("b", 0, 0.0, 3.0),
            candidate("c", 0, 0.0, 1.0)], 2.0)
        self.assertEqual(choice.entry, "a")

    def test_an_unmeasured_entry_does_not_displace_an_earlier_one(self):
        choice = pick_cost.choose([
            candidate("a", 0, 1.0, 3.0), candidate("b", 0, None, None)], 2.0)
        self.assertEqual(choice.entry, "a")

    def test_measured_entries_are_compared_around_an_unmeasured_one(self):
        choice = pick_cost.choose([
            candidate("a", 0, 1.0, 3.0), candidate("x", 0, None, None),
            candidate("c", 0, 0.0, 3.0)], 2.0)
        self.assertEqual(choice.entry, "c")

    def test_no_figure_at_all_is_the_chain_order_not_a_failure(self):
        choice = pick_cost.choose([
            candidate("a", 0, None, None), candidate("b", 0, None, None)], 2.0)
        self.assertEqual(choice.entry, "a")
        self.assertEqual([r["total"] for r in choice.rows], [None, None])

    def test_an_entry_missing_from_the_cost_data_is_unmeasured(self):
        choice = pick_cost.choose([
            pick_cost.Candidate("a", 0, None),
            candidate("b", 0, 0.0, 3.0)], 2.0)
        self.assertEqual(choice.entry, "a")
        self.assertIn("no cost data", row_of(choice, "a")["note"])


class OrderTest(unittest.TestCase):

    def test_a_chain_with_no_tiers_is_decided_by_order_alone(self):
        choice = pick_cost.choose([
            candidate("a", None, 1.0, 3.0), candidate("b", None, 0.0, 3.0)],
            None)
        self.assertEqual(choice.entry, "a")
        self.assertIn("declares no tiers", choice.why)

    def test_the_rows_still_show_the_cost_of_a_chain_with_no_tiers(self):
        choice = pick_cost.choose([
            candidate("a", None, 0.5, 3.0), candidate("b", None, 0.0, 3.0)],
            None)
        self.assertAlmostEqual(row_of(choice, "a")["cost"], 1.5)
        self.assertIsNone(row_of(choice, "a")["total"])

    def test_one_entry_is_the_pick_whatever_it_costs(self):
        choice = pick_cost.choose([candidate("a", 0, 1.0, 3.0)], 2.0)
        self.assertEqual(choice.entry, "a")
        self.assertIn("only", choice.why)

    def test_nothing_available_is_no_choice(self):
        self.assertIsNone(pick_cost.choose([], 2.0).entry)


class WhyTest(unittest.TestCase):

    def test_the_winner_says_what_it_beat_and_by_how_much(self):
        choice = pick_cost.choose([
            candidate("scarce/a", 0, 1.0, 3.0),
            candidate("expiring/b", 0, 0.0, 3.0)], 2.0)
        self.assertIn("scarce/a", choice.why)
        self.assertIn("0.00", choice.why)
        self.assertIn("3.00", choice.why)

    def test_a_kept_first_entry_says_no_later_one_totals_less(self):
        choice = pick_cost.choose([
            candidate("a", 0, 0.0, 3.0), candidate("b", 0, 1.0, 3.0)], 2.0)
        self.assertIn("no later entry", choice.why)


class SteppedDownTest(unittest.TestCase):

    def test_a_lower_tier_choice_says_it_stepped_down_and_by_how_much(self):
        choice = pick_cost.choose([
            candidate("top", 0, 1.0, 3.0), candidate("lower", 1, 0.0, 3.0)],
            2.0)
        self.assertEqual(
            pick_cost.stepped_down(choice),
            "stepped down from tier 0 (top, total 3.00) to tier 1 (lower, "
            "total 2.00): the cost saved is more than the penalty")

    def test_a_choice_of_the_best_tier_is_not_a_step_down(self):
        choice = pick_cost.choose([
            candidate("top", 0, 0.0, 3.0), candidate("lower", 1, 0.0, 3.0)],
            2.0)
        self.assertIsNone(pick_cost.stepped_down(choice))

    def test_a_chain_with_no_tiers_never_steps_down(self):
        choice = pick_cost.choose([
            candidate("a", None, 1.0, 3.0), candidate("b", None, 0.0, 3.0)],
            None)
        self.assertIsNone(pick_cost.stepped_down(choice))

    def test_the_best_tier_entry_is_the_cheapest_measured_of_that_tier(self):
        choice = pick_cost.choose([
            candidate("a", 0, 1.0, 3.0), candidate("b", 0, 0.9, 3.0),
            candidate("lower", 1, 0.0, 3.0)], 2.0)
        self.assertIn("(b, total 2.70)", pick_cost.stepped_down(choice))


class TextTest(unittest.TestCase):

    def test_a_row_is_one_line_of_its_figures(self):
        choice = pick_cost.choose([candidate(
            "e", 1, 0.5, 4.0, pool="Claude week")], 2.0)
        self.assertEqual(
            pick_cost.row_text(choice.rows[0]),
            "e: tier 1, Claude week, price 0.50, per merge 4.00 pp, cost "
            "2.00, penalty 0.00, total 2.00")

    def test_a_paid_price_is_in_points_per_dollar_and_its_cost_in_dollars(self):
        choice = pick_cost.choose([candidate(
            "e", 0, 2.27, 0.5, pool="paid:anthropic",
            price_unit=pick_cost.PRICE_PER_USD, per_merge_unit="usd")], 2.0)
        self.assertEqual(
            pick_cost.row_text(choice.rows[0]),
            "e: tier 0, paid:anthropic, price 2.27 pp/usd, per merge 0.50 "
            "usd, cost 1.14, penalty 0.00, total 1.14")

    def test_a_damaged_figure_is_unmeasured_not_a_number(self):
        for bad in ("1.0", True, float("nan"), float("inf"), None, [1]):
            with self.subTest(bad=bad):
                row = pick_cost.choose(
                    [candidate("e", 0, bad, 3.0)], 2.0).rows[0]
                self.assertIsNone(row["price"])
                self.assertIsNone(row["total"])


if __name__ == "__main__":
    unittest.main()
