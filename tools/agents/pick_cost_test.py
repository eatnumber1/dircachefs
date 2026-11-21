# SPDX-License-Identifier: MIT
"""Tests for pick_cost.py: the choice among a role's available entries.

Every figure is worked out by hand. An entry costs `price x per_merge` pool
points a merged step; its loss is that cost, or zero where the pool is free or
has a surplus that would expire unspent; it totals its loss plus `penalty`
for each tier below the best available tier (F965, Main 431-433).
"""

import datetime
import unittest
from unittest import mock

import pick_cost


def candidate(entry, tier, price, per_merge, admission=None, **extra):
    """A candidate whose cost figures are the given ones, and admission's
    view of it (pick_cost.Candidate) if given."""
    facts = {"pool": "Some week", "price": price, "per_merge": per_merge}
    facts.update(extra)
    if admission is None:
        return pick_cost.Candidate(entry, tier, facts)
    return pick_cost.Candidate(entry, tier, facts, admission)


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

    def test_equal_totals_go_by_name_not_by_the_chain_order(self):
        # Main 433: a model that meets the bar is considered equally to all
        # others that met it; the stable last tie-break is the entry's name.
        choice = pick_cost.choose([
            candidate("b", 0, 0.5, 2.0), candidate("a", 0, 0.25, 4.0)], 2.0)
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
    """An unmeasured loss is unknown: it ranks after every known one and
    never stops the comparison (Brooks's openai/gpt-6.1-sol, F965)."""

    def test_an_entry_with_no_price_ranks_after_a_measured_one(self):
        choice = pick_cost.choose([
            candidate("a", 0, None, 3.0, price_why="no meter reading"),
            candidate("b", 0, 0.0, 3.0)], 2.0)
        self.assertEqual(choice.entry, "b")
        self.assertIsNone(row_of(choice, "a")["cost"])
        self.assertIsNone(row_of(choice, "a")["loss"])
        self.assertIn("no meter reading", row_of(choice, "a")["note"])
        self.assertIn("1 unmeasured, ranked after", choice.why)

    def test_an_entry_with_no_cost_per_merge_ranks_after_too(self):
        choice = pick_cost.choose([
            candidate("a", 0, 0.5, None, per_merge_why="no merged step"),
            candidate("b", 0, 1.0, 3.0)], 2.0)
        self.assertEqual(choice.entry, "b")
        self.assertIn("no merged step", row_of(choice, "a")["note"])

    def test_an_unmeasured_first_entry_does_not_stop_the_comparison(self):
        choice = pick_cost.choose([
            candidate("a", 0, None, None), candidate("b", 0, 0.5, 3.0),
            candidate("c", 0, 0.0, 1.0)], 2.0)
        self.assertEqual(choice.entry, "c")

    def test_an_unmeasured_entry_does_not_displace_a_measured_one(self):
        choice = pick_cost.choose([
            candidate("a", 0, 1.0, 3.0), candidate("b", 0, None, None)], 2.0)
        self.assertEqual(choice.entry, "a")

    def test_measured_entries_are_compared_around_an_unmeasured_one(self):
        choice = pick_cost.choose([
            candidate("a", 0, 1.0, 3.0), candidate("x", 0, None, None),
            candidate("c", 0, 0.0, 3.0)], 2.0)
        self.assertEqual(choice.entry, "c")

    def test_no_figure_at_all_is_a_choice_by_name_not_a_failure(self):
        choice = pick_cost.choose([
            candidate("b", 0, None, None), candidate("a", 0, None, None)], 2.0)
        self.assertEqual(choice.entry, "a")
        self.assertEqual([r["total"] for r in choice.rows], [None, None])
        self.assertIn("no entry that can start now has a measured loss",
                      choice.why)

    def test_an_entry_missing_from_the_cost_data_is_unmeasured(self):
        choice = pick_cost.choose([
            pick_cost.Candidate("a", 0, None),
            candidate("b", 0, 1.0, 3.0)], 2.0)
        self.assertEqual(choice.entry, "b")
        self.assertIn("no cost data", row_of(choice, "a")["note"])

    def test_a_free_pool_has_no_loss_whatever_its_cost_per_merge(self):
        choice = pick_cost.choose([
            candidate("a", 0, 1.0, 3.0),
            candidate("b", 0, 0.0, None, per_merge_why="no merged step")],
            2.0)
        self.assertEqual(row_of(choice, "b")["loss"], 0.0)
        self.assertEqual(choice.entry, "b")


class LossTest(unittest.TestCase):
    """Loss is zero for free capacity and for a surplus that would expire
    unspent; otherwise it is the cost (Main 431)."""

    def test_a_surplus_that_would_expire_has_no_loss(self):
        choice = pick_cost.choose([
            candidate("dear", 0, 0.2, 3.0, surplus=False),
            candidate("surplus", 0, 0.9, 3.0, surplus=True)], 2.0)
        self.assertAlmostEqual(row_of(choice, "surplus")["cost"], 2.7)
        self.assertEqual(row_of(choice, "surplus")["loss"], 0.0)
        self.assertAlmostEqual(row_of(choice, "dear")["loss"], 0.6)
        self.assertEqual(choice.entry, "surplus")

    def test_a_pool_with_no_surplus_loses_its_cost(self):
        row = pick_cost.choose(
            [candidate("a", 0, 0.5, 3.0, surplus=False)], 2.0).rows[0]
        self.assertAlmostEqual(row["loss"], 1.5)
        self.assertAlmostEqual(row["total"], 1.5)

    def test_a_surplus_has_no_loss_even_with_no_cost_per_merge(self):
        row = pick_cost.choose(
            [candidate("a", 0, 0.5, None, surplus=True)], 2.0).rows[0]
        self.assertEqual(row["loss"], 0.0)

    def test_a_paid_dollar_has_no_surplus(self):
        row = pick_cost.choose([candidate(
            "a", 0, 2.0, 0.5, surplus=True,
            price_unit=pick_cost.PRICE_PER_USD)], 2.0).rows[0]
        self.assertAlmostEqual(row["loss"], 1.0)

    def test_the_penalty_still_counts_against_a_lower_tier_with_no_loss(self):
        choice = pick_cost.choose([
            candidate("top", 0, 0.5, 3.0, surplus=False),
            candidate("lower", 1, 0.9, 3.0, surplus=True)], 2.0)
        # 1.5 against 0 + 2.
        self.assertEqual(choice.entry, "top")


class AdmissionTest(unittest.TestCase):
    """An entry admission would refuse now ranks last (Main 431): no job
    queues behind a full pool or a busy slot while another entry can start
    now."""

    def test_a_refused_entry_ranks_last_however_cheap(self):
        choice = pick_cost.choose([
            candidate("free", 0, 0.0, 3.0,
                      admission={"refused": "Plus week at its ceiling"}),
            candidate("dear", 0, 1.0, 3.0)], 2.0)
        self.assertEqual(choice.entry, "dear")
        self.assertEqual(row_of(choice, "free")["refused"],
                         "Plus week at its ceiling")
        self.assertIn("1 refused by admission now, ranked last", choice.why)

    def test_a_refused_entry_ranks_after_an_unmeasured_one(self):
        choice = pick_cost.choose([
            candidate("free", 0, 0.0, 3.0,
                      admission={"refused": "at its concurrency limit"}),
            candidate("unknown", 0, None, None)], 2.0)
        self.assertEqual(choice.entry, "unknown")
        # Hamming, F965 style seat f965b (message 479): the refused entry's
        # loss is measured, and the winner does not rank after itself.
        self.assertEqual(
            choice.why,
            "no entry that can start now has a measured loss; unknown ranks "
            "first by its tier, then its window ends first, then its jobs "
            "have the shortest measured service, then its name; 1 refused by "
            "admission now, ranked last")

    def test_only_the_unmeasured_entries_below_the_winner_are_counted(self):
        choice = pick_cost.choose([
            candidate("first", 0, None, None),
            candidate("second", 0, None, None)], 2.0)
        self.assertEqual(choice.entry, "first")
        self.assertTrue(choice.why.endswith("; 1 unmeasured, ranked after"),
                        choice.why)

    def test_when_every_entry_is_refused_the_least_loss_is_still_named(self):
        choice = pick_cost.choose([
            candidate("dear", 0, 1.0, 3.0, admission={"refused": "full"}),
            candidate("free", 0, 0.0, 3.0, admission={"refused": "busy"})],
            2.0)
        self.assertEqual(choice.entry, "free")
        self.assertIn("admission refuses every entry now", choice.why)


class TieTest(unittest.TestCase):
    """Equal totals go to the window that ends first, then the shortest
    measured service, then the name (Main 431)."""

    def test_a_zero_window_ends_now_before_geminis_window(self):
        for extra in ({"window_seconds": 0},
                      {"pool": "unpooled", "kind": "free"},
                      {"pool": None, "kind": "local"}):
            with self.subTest(extra=extra):
                choice = pick_cost.choose([
                    candidate("gemini", 0, 1, 1, surplus=True,
                              window_end="2099-11-22T00:00:00Z"),
                    candidate("zero", 0, 0, 0, **extra)], 2)
                self.assertEqual(choice.entry, "zero")
                self.assertEqual(
                    row_of(choice, "zero")["window_end"], pick_cost.ENDS_NOW)

    def test_a_zero_window_ends_first_whatever_the_wall_clock(self):
        # PoolEnd's zero window ends at the pick's own now, before any
        # other window; the host's clock is not the pick's now. Gemini's
        # recorded end, 2026-11-05, is earlier than the day this ran.
        choice = pick_cost.choose([
            candidate("gemini", 0, 1, 1, surplus=True,
                      window_end="2026-11-05T00:00:00Z"),
            candidate("zero", 0, 0, 0, window_seconds=0)], 2)
        self.assertEqual(choice.entry, "zero")

    def test_a_busy_zero_window_does_not_queue_other_pools(self):
        choice = pick_cost.choose([
            candidate("free", 0, 0, 0, kind="free", pool="unpooled",
                      admission={"refused": "at its concurrency limit"}),
            candidate("paid", 0, 1, 1)], 2)
        self.assertEqual(choice.entry, "paid")

    def test_the_window_that_ends_first_wins_a_tie(self):
        choice = pick_cost.choose([
            candidate("a", 0, 0.0, 3.0,
                      admission={"window_end": "2026-11-20T00:00:00Z"}),
            candidate("b", 0, 0.0, 3.0,
                      admission={"window_end": "2026-11-15T00:00:00Z"})],
            2.0)
        self.assertEqual(choice.entry, "b")
        self.assertIn("window ends first", choice.why)

    def test_admissions_window_end_is_newer_than_the_plans(self):
        choice = pick_cost.choose([
            candidate("a", 0, 0.0, 3.0, window_end="2026-11-15T00:00:00Z",
                      admission={"window_end": "2026-11-22T00:00:00Z"}),
            candidate("b", 0, 0.0, 3.0, window_end="2026-11-20T00:00:00Z")],
            2.0)
        self.assertEqual(row_of(choice, "a")["window_end"],
                         "2026-11-22T00:00:00Z")
        self.assertEqual(choice.entry, "b")

    def test_a_known_window_end_beats_an_unknown_one(self):
        choice = pick_cost.choose([
            candidate("a", 0, 0.0, 3.0),
            candidate("b", 0, 0.0, 3.0,
                      admission={"window_end": "2026-11-20T00:00:00Z"})],
            2.0)
        self.assertEqual(choice.entry, "b")

    def test_the_shortest_service_wins_a_tie_of_window_ends(self):
        end = "2026-11-20T00:00:00Z"
        choice = pick_cost.choose([
            candidate("a", 0, 0.0, 3.0,
                      admission={"window_end": end, "service": 900.0}),
            candidate("b", 0, 0.0, 3.0,
                      admission={"window_end": end, "service": 300.0})],
            2.0)
        self.assertEqual(choice.entry, "b")
        self.assertIn("shortest measured service", choice.why)

    def test_the_window_comes_before_the_service(self):
        choice = pick_cost.choose([
            candidate("a", 0, 0.0, 3.0, admission={
                "window_end": "2026-11-15T00:00:00Z", "service": 900.0}),
            candidate("b", 0, 0.0, 3.0, admission={
                "window_end": "2026-11-20T00:00:00Z", "service": 300.0})],
            2.0)
        self.assertEqual(choice.entry, "a")

    def test_the_two_tie_breaks_may_be_swapped(self):
        # Main 432: steps (3) and (4) stay separate so that russ may swap
        # them; TIE_BREAKS is their order.
        self.assertEqual(pick_cost.TIE_BREAKS, ("window_end", "service"))
        swapped = tuple(reversed(pick_cost.TIE_BREAKS))
        with mock.patch.object(pick_cost, "TIE_BREAKS", swapped):
            choice = pick_cost.choose([
                candidate("a", 0, 0.0, 3.0, admission={
                    "window_end": "2026-11-15T00:00:00Z", "service": 900.0}),
                candidate("b", 0, 0.0, 3.0, admission={
                    "window_end": "2026-11-20T00:00:00Z", "service": 300.0})],
                2.0)
        self.assertEqual(choice.entry, "b")

    def test_local_capacity_comes_before_a_free_provider_in_a_tie(self):
        # Main 431: Yubaba stays first. Its capacity is ours; a free
        # provider's rate limit is shared with every other user of it.
        choice = pick_cost.choose([
            candidate("nvidia/m", 1, 0.0, 0.0, kind="free"),
            candidate("yubaba/m", 1, 0.0, 0.0, kind="local")], 2.0)
        self.assertEqual(choice.entry, "yubaba/m")

    def test_a_tie_on_everything_goes_by_name(self):
        choice = pick_cost.choose([
            candidate("b", 0, 0.0, 3.0), candidate("a", 0, 0.0, 3.0)], 2.0)
        self.assertEqual(choice.entry, "a")
        self.assertIn("by name", choice.why)


class ModelConformanceTest(unittest.TestCase):
    """Keep pick_cost and admission_pick_loss.tla:Picks from drifting.

    Restate formal/MC_admission_pick_loss.tla's Busy and Expiry constants,
    selected by MC_admission_pick_loss.cfg and its _expiry.cfg. Both known
    bugs use these same cells, changing only PickPolicy. Durations are
    Busy a=3, b=1 and Expiry early=late=1; arrivals are Busy a=b=0,
    Expiry early=0, late=2 (late is eligible only for long).
    """

    def test_loss_matches_the_design_and_both_counterexample_cells(self):
        now = datetime.datetime(2099, 11, 19, tzinfo=datetime.timezone.utc)
        # (pool, price, window length, room, pending demand, occupants).
        # Busy: ceiling=2, slots=1, cost=1 for each job on each pool.
        design = [("free", 0, 0, 2, 2, 0), ("paid", 1, 4, 2, 2, 0)]
        busy = [("free", 0, 0, 1, 1, 1), ("paid", 1, 4, 2, 1, 0)]
        # Expiry: ceiling=slots=cost=1; only early has arrived at now=0.
        expiry = [("short", 0, 2, 1, 1, 0), ("long", 0, 4, 1, 1, 0)]
        for name, cells, expected, broken in (
                ("design", design, "free", None),
                ("ignore-busy", busy, "paid", set()),
                ("ignore-expiry", expiry, "short", {"long", "short"})):
            with self.subTest(cell=name):
                candidates = []
                ends, losses, idle = {}, {}, set()
                for pool, price, window, room, demand, occupants in cells:
                    # PoolEnd's zero window is the next model tick; in
                    # production instantaneous capacity ends now.
                    ends[pool] = window or 1
                    losses[pool] = 0 if price == 0 or room >= demand else price
                    if occupants < 1:
                        idle.add(pool)
                    end = (now + datetime.timedelta(seconds=window)).strftime(
                        "%Y-%m-%dT%H:%M:%SZ") if window else None
                    candidates.append(candidate(
                        pool, 0, price, 1, window_seconds=window,
                        surplus=room >= demand, admission={
                            "window_end": end,
                            "refused": None if occupants < 1 else "busy"}))
                free = {p for p in idle if losses[p] == 0}
                least = {p for p in losses if losses[p] == min(losses.values())}
                eligible = free or (least & idle)
                picks = {p for p in eligible if ends[p] == min(
                    ends[q] for q in eligible)}
                choice = pick_cost.choose(candidates, 0)
                self.assertEqual(picks, {expected})
                self.assertEqual(choice.entry, expected)
                if name == "ignore-busy":
                    wrong = {p for p in least if ends[p] == min(
                        ends[q] for q in least)} & idle
                    self.assertEqual(wrong, broken)
                    self.assertNotIn(choice.entry, wrong)
                if name == "ignore-expiry":
                    wrong = free or (least & idle)
                    self.assertEqual(wrong, broken)
                    self.assertNotIn(choice.entry, wrong - picks)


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

    def test_a_first_entry_that_wins_says_what_it_beat_too(self):
        choice = pick_cost.choose([
            candidate("a", 0, 0.0, 3.0), candidate("b", 0, 1.0, 3.0)], 2.0)
        self.assertIn("below b at 3.00", choice.why)


class SteppedDownTest(unittest.TestCase):

    def test_a_lower_tier_choice_says_it_stepped_down_and_by_how_much(self):
        choice = pick_cost.choose([
            candidate("top", 0, 1.0, 3.0), candidate("lower", 1, 0.0, 3.0)],
            2.0)
        self.assertEqual(
            pick_cost.stepped_down(choice),
            "stepped down from tier 0 (top, total 3.00) to tier 1 (lower, "
            "total 2.00): the loss saved is more than the penalty")

    def test_a_step_down_past_a_refused_tier_says_admission_refused_it(self):
        choice = pick_cost.choose([
            candidate("top", 0, 0.0, 3.0, admission={"refused": "full"}),
            candidate("lower", 1, 1.0, 3.0)], 2.0)
        self.assertEqual(choice.entry, "lower")
        self.assertEqual(
            pick_cost.stepped_down(choice),
            "stepped down from tier 0 to tier 1 (lower): admission refuses "
            "every tier 0 entry now (top: full)")

    def test_a_step_down_past_an_unmeasured_tier_says_so(self):
        choice = pick_cost.choose([
            candidate("top", 0, None, None), candidate("lower", 1, 0.0, 3.0)],
            2.0)
        self.assertEqual(choice.entry, "lower")
        self.assertIn("(top, total unmeasured)",
                      pick_cost.stepped_down(choice))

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
            "2.00, loss 2.00, penalty 0.00, total 2.00")

    def test_a_paid_price_is_in_points_per_dollar_and_its_cost_in_dollars(self):
        choice = pick_cost.choose([candidate(
            "e", 0, 2.27, 0.5, pool="paid:anthropic",
            price_unit=pick_cost.PRICE_PER_USD, per_merge_unit="usd")], 2.0)
        self.assertEqual(
            pick_cost.row_text(choice.rows[0]),
            "e: tier 0, paid:anthropic, price 2.27 pp/usd, per merge 0.50 "
            "usd, cost 1.14, loss 1.14, penalty 0.00, total 1.14")

    def test_a_surplus_and_a_refusal_are_said_on_the_line(self):
        choice = pick_cost.choose([candidate(
            "e", 0, 0.5, 4.0, pool="Claude week", surplus=True,
            admission={"refused": "full", "window_end": "2026-11-20T00:00:00Z",
                       "service": 300.0})], 2.0)
        self.assertEqual(
            pick_cost.row_text(choice.rows[0]),
            "e: tier 0, Claude week, price 0.50, per merge 4.00 pp, cost "
            "2.00, loss 0.00 (surplus), penalty 0.00, total 0.00, window "
            "ends 2026-11-20T00:00:00Z, service 300 s, refused by admission "
            "(full)")

    def test_a_measured_zero_cost_is_no_surplus(self):
        # Hamming, F965 style seat (message 470, item 7): the surplus is the
        # plan's fact, not inferred from a loss of zero on a priced pool.
        choice = pick_cost.choose([candidate(
            "e", 0, 0.5, 0.0, pool="Claude week", surplus=False)], 2.0)
        self.assertFalse(choice.rows[0]["surplus"])
        self.assertEqual(
            pick_cost.row_text(choice.rows[0]),
            "e: tier 0, Claude week, price 0.50, per merge 0.00 pp, cost "
            "0.00, loss 0.00, penalty 0.00, total 0.00")

    def test_a_damaged_figure_is_unmeasured_not_a_number(self):
        for bad in ("1.0", True, float("nan"), float("inf"), None, [1]):
            with self.subTest(bad=bad):
                row = pick_cost.choose(
                    [candidate("e", 0, bad, 3.0)], 2.0).rows[0]
                self.assertIsNone(row["price"])
                self.assertIsNone(row["total"])


if __name__ == "__main__":
    unittest.main()
