# SPDX-License-Identifier: MIT
"""A model check of the API credit's contract (plan step F633).

The real code (api_credit, api_audit) is driven by random sequences of what
the world can do, against a model of the true balance:

- requests that overlap, each admitted by api_credit.admissible and priced
  by the ledger with a mispricing of up to MISPRICE either way (the reserve
  bounds the ledger's price, not the truth), or charged at its reserve when
  its usage was not seen (a bound row);
- requests left in flight when a reading is taken, finished later, or
  never (an orphan);
- Console readings in whole cents, rounded either way, that lag the true
  balance by a bounded time (LAG_SECONDS: the Console has not shown the
  spend of the last seconds), taken at any time, and audited.

Properties:

1. The purchased balance is never reachable: the true promotional balance
   never goes below zero.
2. A real gap is caught: with a current Console (no lag), a ledger that
   undercounts an audited interval by two cents or more is poisoned by the
   audit (two readings are each off by under a cent, so a gap of two cents
   cannot be rounding), and a ledger that is exact is never poisoned.

3. A reading confirms exactly when the ledger was quiet, and a quiet reading
   restarts the unread count (liveness: the unread limit is not a trap).
4. The lag assumption is the contract: a Console that lags past
   LAG_SETTLE_SECONDS is expected to overdraw (stale below), and the model
   shows it, so the assumption stays written down and measured.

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
# The scale the world's steps (seconds to minutes) are laid out on; the live
# value is run by LiveValueTest.
MODEL_SETTLE = 1800
# The Console shows all spend older than this many seconds: half of the
# settle time, the lag the contract is run at; 2 * LAG_SETTLE_SECONDS is
# run by the overdraw test.
LAG_SECONDS = MODEL_SETTLE // 2
# Each sequence does more than before (requests left in flight, orphans), so
# there are fewer of them to keep the test inside its timeout.
SEQUENCES = 100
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
        self.open = []
        self.orphans = 0
        self.last_event = None
        self.refusals = {"unread": 0, "credit": 0}
        self.failure = None
        # Maps a priced fraction of the reserve; stale() spends it all.
        self.full = lambda fraction: fraction
        self.leave_open = rng.choice([0.0, 0.0, 0.3])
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
        self.check_confirmation()
        verdict = None
        if audit:
            verdict = api_audit.audit(self.ledger, START, END, left,
                                      self.now)
            if verdict.status == "poisoned":
                self.poisoned = verdict.text
        self.log("console %d (true %d, lag %ds)%s" % (
            left, self.balance, lag,
            " audit " + verdict.status if verdict else ""))

    def quiet(self):
        """The spec of api_credit.quiet: nothing in flight (an orphan
        included) and nothing recorded for LAG_SETTLE_SECONDS."""
        return not self.open and (
            self.last_event is None or self.last_event <= self.now
            - datetime.timedelta(seconds=api_credit.LAG_SETTLE_SECONDS))

    def check_confirmation(self):
        """Property 3, after a reading: it confirmed exactly when quiet, and
        then the unread count restarted."""
        confirmed = api_credit.confirmed_at(self.ledger) == self.now.replace(
            microsecond=0)
        if confirmed != self.quiet() and not self.failure:
            self.failure = "a reading %s confirmed with %d in flight" % (
                "" if confirmed else "never", len(self.open))
        if self.quiet() and not self.failure:
            unread = api_credit.unread_micro(self.ledger, self.now)
            if unread:
                self.failure = "a quiet reading left %d unread" % unread

    def settle(self, key, reserve):
        priced = round(reserve * self.full(self.rng.uniform(0.02, 1.0)), -2)
        mispricing = (self.rng.uniform(-1, 1) * api_credit.MISPRICE
                      if self.mispricing is None else self.mispricing)
        true = round(priced * (1 + mispricing))
        bound = self.rng.random() < self.bound_chance
        charged = reserve if bound else priced
        api_credit.record(self.ledger, self.now, MODEL, charged / 1e6,
                          "run", settles=key, bound=bound)
        self.last_event = self.now
        self.balance -= true
        self.spends.append((self.now, true))
        self.log("settle %s true %d ledger %d%s" % (
            key, true, charged, " bound" if bound else ""))
        assert true <= reserve * (1 + api_credit.MISPRICE) + 1

    def finish(self):
        """Settles some of the requests in flight; an orphan never."""
        for entry in list(self.open):
            key, reserve, orphan = entry
            if orphan or self.rng.random() < 0.5:
                continue
            self.tick(self.rng.randrange(0, 120))
            self.open.remove(entry)
            self.settle(key, reserve)

    def run(self):
        """Overlapping requests, each admitted by the real rule, then
        settled (or left in flight)."""
        if self.poisoned:
            return
        open_ = []
        run_spent = 0
        for _ in range(self.rng.randrange(1, 5)):
            # 7_560_000 micro-dollars is $7.56, the incident's Opus request
            # reservation and the largest measured
            # (docs/plan/notes/f1169-run-cap.md).
            reserve = self.rng.choice(
                [7_560_000, self.rng.randrange(500_000, 6_000_000, 10_000)])
            if run_spent + reserve > api_credit.RUN_MAX_MICRO:
                continue
            left = api_credit.remaining_micro(self.ledger, self.now)
            unread = api_credit.unread_micro(self.ledger, self.now)
            why = api_credit.admissible(self.ledger, left, unread, reserve)
            if why:
                self.refusals[why] += 1
                self.log("refused %d (left %d unread %d)" % (
                    reserve, left, unread))
                continue
            self.keys += 1
            key = "k%d" % self.keys
            api_credit.reserve(self.ledger, self.now, MODEL, reserve / 1e6,
                               "run", key)
            run_spent += reserve
            self.last_event = self.now
            open_.append((key, reserve))
            self.tick(self.rng.randrange(0, 30))
        self.rng.shuffle(open_)
        for key, reserve in open_:
            if self.rng.random() < self.leave_open:
                orphan = self.rng.random() < 0.1
                self.open.append((key, reserve, orphan))
                self.log("left %s in flight%s" % (
                    key, " (orphan)" if orphan else ""))
                continue
            self.tick(self.rng.randrange(0, 120))
            self.settle(key, reserve)


def play(seed, lag_seconds):
    """One sequence; returns (world, failure or None)."""
    rng = random.Random(seed)
    with tempfile.TemporaryDirectory() as directory:
        world = World(directory, rng, lag_seconds)
        for _ in range(OPS):
            op = rng.random()
            if op < 0.5:
                world.run()
            elif op < 0.6:
                world.finish()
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
            if world.failure:
                return world, world.failure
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


def stale(seed, lag_seconds):
    """Bursts of runs whose bound rows cost their whole reserve, each
    followed by a pause past the settle time and a reading by a Console
    that lags `lag_seconds`. Returns the world."""
    rng = random.Random(seed)
    with tempfile.TemporaryDirectory() as directory:
        world = World(directory, rng, lag_seconds, 200_000_000)
        world.mispricing = 0.0
        world.bound_chance = 1.0
        world.leave_open = 0.0
        world.full = lambda fraction: 1.0
        for _ in range(60):
            for _ in range(6):
                world.run()
            world.tick(api_credit.LAG_SETTLE_SECONDS + 60)
            world.record_console(lag_seconds, audit=False)
            if world.balance < 0:
                break
        return world


class LiveValueTest(unittest.TestCase):
    """The true balance never goes below zero at the live
    LAG_SETTLE_SECONDS, with a Console that lags by half of it, so the model
    does not run only at a patched scale."""

    # Fewer than SEQUENCES: the live settle time is short, so a sequence
    # confirms often, and 30 admit more than the non-vacuity check needs.
    SEQUENCES = 30

    def setUp(self):
        patch = mock.patch.object(api_credit, "LAG_SETTLE_MEASURED",
                                  "2026-11-09")
        patch.start()
        self.addCleanup(patch.stop)

    def test_the_balance_never_goes_below_zero_at_the_live_value(self):
        lag = api_credit.LAG_SETTLE_SECONDS // 2
        admitted = 0
        for seed in range(self.SEQUENCES):
            world, failure = play(seed, lag)
            if failure:
                self.fail("seed %d: %s\n%s" % (
                    seed, failure, "\n".join(world.trace[-25:])))
            admitted += world.keys
        # Not vacuous: requests were admitted and settled.
        self.assertGreater(admitted, self.SEQUENCES)


class ContractTest(unittest.TestCase):

    def setUp(self):
        settle = mock.patch.object(api_credit, "LAG_SETTLE_SECONDS",
                                   MODEL_SETTLE)
        settle.start()
        self.addCleanup(settle.stop)
        # Measured, for the model (the gate has its own tests).
        patch = mock.patch.object(api_credit, "LAG_SETTLE_MEASURED",
                                  "2026-11-09")
        patch.start()
        self.addCleanup(patch.stop)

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

    def test_a_console_that_lags_past_the_settle_time_overdraws(self):
        # The one assumption, written as a property: within it the bursts
        # never overdraw, a Console twice as slow does. (S3 of Opus r6.)
        within = [stale(seed, api_credit.LAG_SETTLE_SECONDS // 2).balance
                  for seed in range(4)]
        beyond = [stale(seed, 2 * api_credit.LAG_SETTLE_SECONDS).balance
                  for seed in range(4)]

        self.assertGreaterEqual(min(within), 0)
        self.assertLess(min(beyond), 0)

    def test_the_purchased_balance_is_never_reached(self):
        refused = {"unread": 0, "credit": 0}
        refused_alive = 0
        for seed in range(SEQUENCES):
            world, failure = play(seed, LAG_SECONDS)
            if failure:
                self.fail("seed %d: %s\n%s" % (
                    seed, failure, "\n".join(world.trace[-40:])))
            for why, count in world.refusals.items():
                refused[why] += count
            refused_alive += bool(
                world.refusals["credit"] and not world.poisoned)
        # Not vacuous: the limits bind, in sequences nothing poisoned.
        self.assertGreater(refused["unread"], 0, refused)
        self.assertGreater(refused["credit"], 0, refused)
        self.assertGreater(refused_alive, SEQUENCES // 20, refused_alive)

    def test_mutants_of_the_confirmation_rule_are_caught(self):
        def failures():
            return sum(bool(play(seed, LAG_SECONDS)[1])
                       for seed in range(25))

        self.assertEqual(failures(), 0)
        with mock.patch.object(api_credit, "quiet", lambda *a: False):
            self.assertGreater(failures(), 0)
        with mock.patch.object(api_credit, "quiet", lambda *a: True):
            self.assertGreater(failures(), 0)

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


def _tests(suite):
    for test in suite:
        if isinstance(test, unittest.TestSuite):
            yield from _tests(test)
        else:
            yield test


def load_tests(loader, tests, pattern):
    """Bazel's test sharding, as bazel_gate_test's: a shard runs the tests
    whose position in the sorted list is its index modulo the shard count,
    and touches the status file to say the test supports sharding. Without
    the variables, all run. In one process the tests took over 50 s of CPU
    and timed out at 300 s on a loaded host; one test a shard keeps every
    sequence and seed, and the largest shard takes about a third of that
    (F1357, docs/plan/notes/f1357-credit-model-cpu.md).
    https://bazel.build/reference/test-encyclopedia#test-sharding"""
    total = int(os.environ.get("TEST_TOTAL_SHARDS", "0"))
    if not total:
        return tests
    status = os.environ.get("TEST_SHARD_STATUS_FILE")
    if status:
        with open(status, "a", encoding="utf-8"):
            pass
    index = int(os.environ["TEST_SHARD_INDEX"])
    chosen = sorted(_tests(tests), key=lambda test: test.id())
    suite = unittest.TestSuite()
    suite.addTests(test for position, test in enumerate(chosen)
                   if position % total == index)
    return suite


if __name__ == "__main__":
    unittest.main()
