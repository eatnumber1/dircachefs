# SPDX-License-Identifier: MIT
"""Tests of admission_chain: funding a coordinator chain at live seats.

The cases follow formal/admission_chain_reference.tla (Main 392-393).
"""

import json
import pathlib
import tempfile
import unittest

import admission_chain

ROSTER = """\
| Effort | Foreman |
|---|---|
| product | Brooks (foreman-15) |
| durability | Gray (foreman-17; sub-foreman of Brooks) |
| quota | Erlang (foreman-20) |
| namespace | Liskov (was foreman-7; sub-foreman of Brooks from 2026-11-06) |
"""


def level(owner, pools):
    return {"owner": owner, "points_per_job": pools}


class TreeTest(unittest.TestCase):
    def test_sub_foremen_hang_under_the_foreman_the_roster_names(self):
        tree = admission_chain.dispatch_tree(ROSTER)
        self.assertEqual(tree, {"brooks": None, "gray": "brooks",
                                "erlang": None, "liskov": "brooks"})
        # Main 400: Main is the root of every chain.
        self.assertEqual(admission_chain.chain("gray", tree),
                         ["gray", "brooks", "main"])
        self.assertEqual(admission_chain.chain("erlang", tree),
                         ["erlang", "main"])
        self.assertEqual(admission_chain.chain("main", tree), ["main"])

    def test_a_cycle_or_an_unnamed_parent_is_no_chain(self):
        for text in ("| a | Gray (foreman-17; sub-foreman of Brooks) |\n"
                     "| b | Brooks (foreman-15; sub-foreman of Gray) |\n",
                     "| a | Gray (foreman-17; sub-foreman of Nobody) |\n"):
            tree = admission_chain.dispatch_tree(text)
            with self.assertRaises(ValueError):
                admission_chain.chain("gray", tree)


class SeatTest(unittest.TestCase):
    def test_the_seat_is_read_from_the_live_session_not_config(self):
        pools = {"claude": ["max-5h", "max-week"],
                 "openai/gpt-6.1-sol": ["plus-5h", "plus-week"]}
        with tempfile.TemporaryDirectory() as directory:
            state = pathlib.Path(directory) / "foreman-15.session.json"
            state.write_text(json.dumps({"model": "openai/gpt-6.1-sol",
                                         "backend": "opencode"}))
            seat = admission_chain.seat(str(state), pools.get)
            self.assertEqual(seat["pools"], ["plus-5h", "plus-week"])
            # russ moves Brooks to Max: the next read re-homes the seat.
            state.write_text(json.dumps({"model": "claude-opus-5-5",
                                         "backend": "claude"}))
            seat = admission_chain.seat(str(state), pools.get)
            self.assertEqual(seat["pools"], ["max-5h", "max-week"])
            self.assertEqual(seat["model"], "claude-opus-5-5")

    def test_an_unreadable_session_has_no_seat(self):
        self.assertIsNone(admission_chain.seat("/nonexistent/x.session.json",
                                               lambda model: ["p"]))


class PointsPerJobTest(unittest.TestCase):
    def test_tokens_are_priced_at_the_current_seat_rate(self):
        rates = {"max-5h": 1e-6, "plus-5h": 2e-6}
        self.assertEqual(admission_chain.points_per_job(
            3e6, ["plus-5h"], rates), {"plus-5h": 6.0})
        self.assertEqual(admission_chain.points_per_job(
            3e6, ["max-5h"], rates), {"max-5h": 3.0})

    def test_unknown_tokens_or_rate_is_unknown_not_zero(self):
        self.assertIsNone(admission_chain.points_per_job(
            None, ["max-5h"], {"max-5h": 1e-6}))
        self.assertIsNone(admission_chain.points_per_job(
            1e6, ["max-5h"], {}))

    def test_a_free_level_costs_nothing_anywhere(self):
        self.assertEqual(admission_chain.points_per_job(
            0, ["max-5h"], {}), {"max-5h": 0.0})


class FundTest(unittest.TestCase):
    """Fixture of MC_admission_chain_reference: top on max (rate 1),
    sub on plus (rate 2), one token per job each, workers on their own
    co-drawn pools with leaf-only supply in jobs."""

    def fund(self, levels, remaining, leaf_jobs=3, demand=3, shared=None):
        return admission_chain.fund(levels, remaining, leaf_jobs, demand,
                                    leaf_costs=shared or {})

    def test_every_level_is_reserved_for_the_jobs_the_chain_reaches(self):
        body = self.fund([level("brooks", {"max": 1}),
                          level("gray", {"plus": 2})],
                         {"max": 5, "plus": 5})
        self.assertEqual(body["reachable_jobs"], 2)
        self.assertEqual(sorted((row["owner"], row["pool"], row["points"])
                                for row in body["reservations"]),
                         [("brooks", "max", 2), ("gray", "plus", 4)])
        self.assertEqual(len(body["breaches"]), 1)
        breach, = body["breaches"]
        self.assertEqual((breach["owner"], breach["pool"],
                          breach["stranded_jobs"]), ("gray", "plus", 1))

    def test_one_hop_funding_would_strand_the_top_level(self):
        # The reference's one-hop mutation reserved nothing for top.
        body = self.fund([level("brooks", {"max": 1}),
                          level("gray", {"plus": 2})],
                         {"max": 5, "plus": 10})
        self.assertIn(("brooks", "max", 3),
                      [(row["owner"], row["pool"], row["points"])
                       for row in body["reservations"]])
        self.assertEqual(body["breaches"], [])

    def test_levels_on_one_pool_add_their_need(self):
        body = self.fund([level("brooks", {"max": 1}),
                          level("gray", {"max": 1})], {"max": 5})
        self.assertEqual(body["reachable_jobs"], 2)
        self.assertEqual({row["owner"] for row in body["breaches"]},
                         {"brooks", "gray"})

    def test_a_seat_shared_with_the_workers_counts_their_cost(self):
        body = self.fund([level("brooks", {"max": 1})], {"max": 4},
                         shared={"max": 1})
        self.assertEqual(body["reachable_jobs"], 2)

    def test_a_free_level_holds_nothing_and_binds_nothing(self):
        body = self.fund([level("brooks", {"max": 0}),
                          level("gray", {"plus": 2})],
                         {"max": 0, "plus": 10})
        self.assertEqual(body["reachable_jobs"], 3)
        self.assertEqual([row["owner"] for row in body["reservations"]],
                         ["gray"])
        self.assertEqual(body["breaches"], [])

    def test_slot_leaves_bound_the_jobs_by_their_own_supply(self):
        body = self.fund([level("brooks", {"max": 1})], {"max": 5},
                         leaf_jobs=2)
        self.assertEqual(body["reachable_jobs"], 2)
        self.assertEqual(body["reservations"][0]["points"], 2)
        self.assertEqual(body["breaches"], [])

    def test_unknown_level_cost_reserves_nothing_and_says_so(self):
        body = self.fund([level("brooks", None), level("gray", {"plus": 2})],
                         {"plus": 10})
        self.assertEqual(body["reservations"], [])
        self.assertEqual(body["reachable_jobs"], None)
        self.assertEqual(body["uncertain"][0]["owner"], "brooks")

    def test_unknown_leaf_supply_or_remaining_reserves_nothing(self):
        body = self.fund([level("brooks", {"max": 1})], {"max": 5},
                         leaf_jobs=None)
        self.assertEqual(body["reservations"], [])
        self.assertTrue(body["uncertain"])
        body = self.fund([level("brooks", {"max": 1})], {})
        self.assertEqual(body["reservations"], [])
        self.assertTrue(body["uncertain"])

    def test_no_demand_reserves_nothing(self):
        body = self.fund([level("brooks", {"max": 1})], {"max": 5}, demand=0)
        self.assertEqual(body["reservations"], [])
        self.assertEqual(body["breaches"], [])


def turn(ident, owner, reads, origins=()):
    return {"id": ident, "owner": owner, "reads": reads,
            "origins": [dict({"sender": None, "turn": None, "job": None},
                             **origin) for origin in origins],
            "source": "synthetic " + ident}


def run(job, parent, owner):
    return {"job": job, "parent": parent, "owner": owner}


class TokensPerJobTest(unittest.TestCase):
    """Each coordinator's stamped turns are attributed to the dependent jobs
    they dispatched, launched or read (Main 392-393)."""

    def test_every_level_of_a_chain_is_charged_per_dependent_job(self):
        turns = [turn("tb", "brooks", 600),
                 turn("tg", "gray", 300, [{"sender": "brooks",
                                           "turn": "tb"}]),
                 turn("tg-read", "gray", 100, [
                     {"sender": "gray", "turn": "tg", "job": "run-1"},
                     {"sender": "gray", "turn": "tg", "job": "run-2"}])]
        jobs = [run("run-1", "tg", "gray"), run("run-2", "tg", "gray"),
                run("run-3", "tg", "gray")]
        body = admission_chain.tokens_per_job(turns, jobs)
        self.assertEqual(body["brooks"]["tokens_per_job"], 200)
        # Launch and read turns together, over the three jobs they touched.
        self.assertEqual(body["gray"]["tokens_per_job"], 400 / 3)
        self.assertEqual(body["gray"]["jobs"], 3)

    def test_a_turn_linked_to_no_job_is_left_out_and_counted(self):
        turns = [turn("plan", "gray", 1000), turn("tg", "gray", 300)]
        body = admission_chain.tokens_per_job(
            turns, [run("run-1", "tg", "gray")])
        self.assertEqual(body["gray"]["tokens_per_job"], 300)
        self.assertEqual(body["gray"]["unattributed_turns"], 1)

    def test_a_follow_up_launch_is_not_credited_to_the_first_launch(self):
        # tg-read reads run-1 and launches run-2: run-2 is tg-read's job,
        # not tg's, so tg's cost is not spread over work it did not start.
        turns = [turn("tg", "gray", 300),
                 turn("tg-read", "gray", 100, [
                     {"sender": "gray", "turn": "tg", "job": "run-1"}])]
        jobs = [run("run-1", "tg", "gray"), run("run-2", "tg-read", "gray")]
        body = admission_chain.tokens_per_job(turns, jobs)
        self.assertEqual(body["gray"]["tokens_per_job"], 200)

    def test_a_coordinator_with_no_attributed_job_has_no_measurement(self):
        body = admission_chain.tokens_per_job(
            [turn("tb", "brooks", 600)], [])
        self.assertNotIn("brooks", body)

    def test_main_is_charged_for_the_jobs_its_messages_start(self):
        # Main 400: Main's messages carry the sender "main" and no sending
        # turn; its transcript's reads are one session-level turn.
        turns = [{"id": admission_chain.session_turn("main"), "owner": "main",
                  "reads": 900, "origins": [], "source": "transcript"},
                 turn("tb", "brooks", 600, [{"sender": "main"}])]
        jobs = [run("run-%d" % index, "tb", "brooks") for index in range(3)]
        body = admission_chain.tokens_per_job(turns, jobs)
        self.assertEqual(body["main"]["tokens_per_job"], 300)
        self.assertEqual(body["brooks"]["tokens_per_job"], 200)

    def test_a_dispatch_cycle_terminates(self):
        turns = [turn("a", "brooks", 10, [{"turn": "b"}]),
                 turn("b", "gray", 10, [{"turn": "a"}])]
        body = admission_chain.tokens_per_job(
            turns, [run("run-1", "b", "gray")])
        self.assertEqual(body["gray"]["tokens_per_job"], 10)
        self.assertEqual(body["brooks"]["tokens_per_job"], 10)


if __name__ == "__main__":
    unittest.main()
