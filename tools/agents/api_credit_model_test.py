# SPDX-License-Identifier: MIT
"""A model check of the API credit's contract (plan step F633).

The real code (api_credit, api_audit) is driven by random sequences of what
the world can do, against a model of the true balance:

- requests that overlap, each admitted by api_credit.admissible and priced
  by the ledger with a mispricing of up to MISPRICE either way (the reserve
  bounds the ledger's price, not the truth), or charged at its reserve when
  its usage was not seen (a bound row);
- Console readings in whole cents, rounded either way, that lag the true
  balance by a bounded time (LAG_SECONDS: the Console has not shown the
  spend of the last seconds), taken at any time, and audited when nothing is
  in flight.

Properties:

1. The purchased balance is never reachable: the true promotional balance
   never goes below zero.
2. A real gap is caught: with a current Console (no lag), a ledger that
   undercounts an audited interval by two cents or more is poisoned by the
   audit (two readings are each off by under a cent, so a gap of two cents
   cannot be rounding), and a ledger that is exact is never poisoned.

The contract is the model's: the assumptions are its inputs (LAG_SECONDS,
MISPRICE, the cent), and a failing sequence prints its seed and trace.
"""

import datetime
import math
import os
import random
import tempfile
import unittest
from unittest import mock

import api_audit
import api_credit
import hermetic_home

UTC = datetime.timezone.utc
START = datetime.datetime(2026, 11, 7, 1, 0, 0, tzinfo=UTC)
END = datetime.datetime(2026, 12, 10, tzinfo=UTC)
MODEL = "claude-opus-5-5"
CENT = api_credit.CENT_MICRO
# The Console shows all spend older than this many seconds: half of
# LAG_SETTLE_SECONDS, the headroom api_credit.py states for its one
# assumption about the Console.
LAG_SECONDS = api_credit.LAG_SETTLE_SECONDS // 2
SEQUENCES = 150
OPS = 60

setUpModule = hermetic_home.set_up_module
tearDownModule = hermetic_home.tear_down_module


class World:
    """The true balance, the ledger on disk and the Console, one sequence."""

    def __init__(self, directory, rng, lag_seconds, start_micro=None):
        self.rng = rng
        self.ledger = os.path.join(directory, "ledger.jsonl")
        self.now = START + datetime.timedelta(hours=1)
        self.lag_seconds = lag_seconds
        self.start_micro = start_micro or rng.randrange(
            20_000_000, 60_000_000, 10_000)
        self.balance = self.start_micro
        self.spends = []
        self.poisoned = None
        self.trace = []
        # A fixed mispricing (the ledger always under- or over-counts) or
        # None for a fresh one per request.
        self.mispricing = rng.choice(
            [-api_credit.MISPRICE, 0.0, api_credit.MISPRICE, None])
        self.rounding = rng.choice([math.floor, round, math.ceil])
        self.bound_chance = rng.choice([0.0, 0.3, 1.0])
        self.keys = 0
        self.record_console(lag=0)

    def log(self, text):
        self.trace.append("%s %s" % (self.now.strftime("%H:%M:%S"), text))

    def tick(self, seconds):
        self.now += datetime.timedelta(seconds=seconds)

    def console_micro(self, lag):
        shown = self.balance + sum(
            amount for when, amount in self.spends
            if when > self.now - datetime.timedelta(seconds=lag))
        return int(self.rounding(shown / CENT)) * CENT

    def tracking_micro(self, lag):
        """The most adversarial lagged value: as close as the lag allows to
        what the ledger itself implies is left, so that the reading agrees
        with the ledger while the truth is lower."""
        low = self.console_micro(0)
        high = self.console_micro(lag)
        held, read_at, _, _ = api_credit.reading(self.ledger)
        costs, _, _ = api_credit.read_rows(self.ledger)
        implied = held - sum(round(c * 1e6) for when, c in costs
                             if when >= read_at)
        return int(self.rounding(min(max(implied, low), high) / CENT)) * CENT

    def record_console(self, lag, audit=True, track=False):
        left = self.tracking_micro(lag) if track else self.console_micro(lag)
        api_credit.record_reading(self.ledger, START, END, left, self.now,
                                  self.start_micro)
        verdict = None
        if audit:
            verdict = api_audit.audit(self.ledger, START, END, left,
                                      self.now)
            if verdict.status == "poisoned":
                self.poisoned = verdict.text
        self.log("console %d (true %d, lag %ds)%s" % (
            left, self.balance, lag,
            " audit " + verdict.status if verdict else ""))

    def run(self):
        """Overlapping requests, each admitted by the real rule, then
        settled."""
        if self.poisoned:
            return
        open_ = []
        run_spent = 0
        for _ in range(self.rng.randrange(1, 5)):
            reserve = self.rng.randrange(500_000, 6_000_000, 10_000)
            if run_spent + reserve > api_credit.RUN_MAX_MICRO:
                continue
            try:
                left = api_credit.remaining_micro(self.ledger, self.now)
                unread = api_credit.unread_micro(self.ledger, self.now)
            except api_credit.CreditError as e:
                raise AssertionError("ledger unreadable: %s" % e)
            if api_credit.admissible(left, unread, reserve):
                self.log("refused %d (left %d unread %d)" % (
                    reserve, left, unread))
                continue
            self.keys += 1
            key = "k%d" % self.keys
            api_credit.reserve(self.ledger, self.now, MODEL, reserve / 1e6,
                               "run", key)
            run_spent += reserve
            open_.append((key, reserve))
            self.tick(self.rng.randrange(0, 30))
        self.rng.shuffle(open_)
        for key, reserve in open_:
            self.tick(self.rng.randrange(0, 120))
            priced = round(reserve * self.rng.uniform(0.02, 1.0), -2)
            mispricing = (self.rng.uniform(-1, 1) * api_credit.MISPRICE
                          if self.mispricing is None else self.mispricing)
            true = round(priced * (1 + mispricing))
            bound = self.rng.random() < self.bound_chance
            charged = reserve if bound else priced
            api_credit.record(self.ledger, self.now, MODEL, charged / 1e6,
                              "run", settles=key, bound=bound)
            self.balance -= true
            self.spends.append((self.now, true))
            self.log("settle %s true %d ledger %d%s" % (
                key, true, charged, " bound" if bound else ""))
            assert true <= reserve * (1 + api_credit.MISPRICE) + 1


def play(seed, lag_seconds):
    """One sequence; returns (world, failure or None)."""
    rng = random.Random(seed)
    with tempfile.TemporaryDirectory() as directory:
        world = World(directory, rng, lag_seconds)
        for _ in range(OPS):
            op = rng.random()
            if op < 0.55:
                world.run()
            elif op < 0.9:
                lag = rng.choice([0, 0, rng.randrange(0, lag_seconds + 1),
                                  lag_seconds])
                world.tick(rng.randrange(1, 600))
                world.record_console(lag, audit=rng.random() < 0.8,
                                     track=rng.random() < 0.5)
            else:
                world.tick(rng.randrange(1, 3600))
            if world.balance < 0:
                return world, "true balance %d is below zero" % world.balance
        return world, None


def lagging(seed, lag_seconds):
    """The Console tracks what the ledger believes as closely as its lag
    allows, with a promotion of the real size and a ledger that
    underprices every request by MISPRICE, and is read often. Returns the
    world."""
    rng = random.Random(seed)
    with tempfile.TemporaryDirectory() as directory:
        world = World(directory, rng, lag_seconds, 200_000_000)
        world.mispricing = api_credit.MISPRICE
        world.rounding = math.ceil
        world.bound_chance = 0.0
        for _ in range(400):
            if rng.random() < 0.5:
                world.run()
            else:
                world.tick(rng.randrange(1, 40))
                world.record_console(lag_seconds, audit=False, track=True)
            if world.balance < 0:
                break
        return world


class ContractTest(unittest.TestCase):

    def test_a_console_that_lags_cannot_be_trusted_before_it_settles(self):
        # With the settle time the contract holds; without it (a reading
        # taken at face value however soon after a cost) the same
        # sequences overdraw the promotion: the model has teeth.
        for seed in range(4):
            world = lagging(seed, 3600)
            self.assertGreaterEqual(
                world.balance, 0, "seed %d\n%s" % (
                    seed, "\n".join(world.trace[-20:])))
        with mock.patch.object(api_credit, "LAG_SETTLE_SECONDS", 0):
            self.assertTrue(any(lagging(seed, 3600).balance < 0
                                for seed in range(4)))

    def test_the_purchased_balance_is_never_reached(self):
        for seed in range(SEQUENCES):
            world, failure = play(seed, LAG_SECONDS)
            if failure:
                self.fail("seed %d: %s\n%s" % (
                    seed, failure, "\n".join(world.trace[-40:])))

    def test_a_real_gap_with_a_current_console_is_caught(self):
        for seed in range(SEQUENCES):
            rng = random.Random(10_000 + seed)
            with tempfile.TemporaryDirectory() as directory:
                ledger = os.path.join(directory, "ledger.jsonl")
                api_credit.write_window(ledger, START, END)
                now = START + datetime.timedelta(hours=1)
                rounding = rng.choice([math.floor, round, math.ceil])
                balance = rng.randrange(40_000_000, 60_000_000, 10_000)

                def read(at):
                    left = int(rounding(balance / CENT)) * CENT
                    api_credit.record_reading(ledger, START, END, left, at)
                    return api_audit.audit(ledger, START, END, left, at)

                self.assertEqual(read(now).status, "baseline")
                gap = rng.choice([0, 0, 2 * CENT, 3 * CENT, 500_000])
                for number in range(rng.randrange(1, 4)):
                    when = now + datetime.timedelta(minutes=number + 1)
                    priced = rng.randrange(100_000, 3_000_000, 10_000)
                    key = "k%d" % number
                    api_credit.reserve(ledger, when, MODEL, priced / 1e6,
                                       "run", key)
                    api_credit.record(ledger, when, MODEL, priced / 1e6,
                                      "run", settles=key)
                    balance -= priced + (gap if number == 0 else 0)
                verdict = read(now + datetime.timedelta(hours=1))
                if gap == 0:
                    self.assertNotEqual(
                        verdict.status, "poisoned",
                        "seed %d: an exact ledger was poisoned" % seed)
                elif gap >= 2 * CENT:
                    self.assertEqual(
                        verdict.status, "poisoned",
                        "seed %d: a gap of %d went uncaught: %s" % (
                            seed, gap, verdict.text))


if __name__ == "__main__":
    unittest.main()
