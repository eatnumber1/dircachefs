# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests for gate_queue: the order in which claims reach admission."""

import fcntl
import os
import tempfile
import threading
import unittest
from unittest import mock

import gate_queue


class Blocked:
    """The blocking flocks of one claim, by file name."""

    def __init__(self, condition):
        self._condition = condition
        self._names = []

    def add(self, name):
        with self._condition:
            self._names.append(name)
            self._condition.notify_all()

    def wait(self, name=None):
        """Returns when the claim has blocked on `name` (any file if None)."""
        with self._condition:
            self._condition.wait_for(
                lambda: any(name is None or n == name for n in self._names))


class TurnTest(unittest.TestCase):

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.directory = os.path.join(tmp.name, "slots")
        self.threads = []
        self.turns = threading.Condition()
        self.releases = []
        self.addCleanup(self.join)
        # Cleanups run last in, first out: the releases are set before the
        # join, so a failed assertion ends the claims instead of hanging.
        self.addCleanup(self.release_all)

    def release_all(self):
        for release in self.releases:
            release.set()

    def join(self):
        for thread in self.threads:
            thread.join()

    def spawn(self, name, land, entered, release):
        """A claim in a thread of its own. The returned Blocked lists the
        files its waits reach a blocking flock on (the test never decides
        from elapsed time). `entered` gets the name when the claim has its
        turn; the claim keeps it until `release` is set."""
        blocked = Blocked(self.turns)
        self.releases.append(release)

        def flock(fd, operation):
            path = os.readlink("/proc/self/fd/%d" % fd)
            blocked.add(os.path.basename(path))
            fcntl.flock(fd, operation)

        def run():
            with gate_queue.turn(self.directory, land, flock=flock):
                with self.turns:
                    entered.append(name)
                    self.turns.notify_all()
                release.wait()

        thread = threading.Thread(target=run)
        self.threads.append(thread)
        thread.start()
        return blocked

    def test_claims_of_a_class_enter_in_the_order_of_their_tickets(self):
        entered = []
        first, second, third = (threading.Event() for _ in range(3))
        self.spawn("a", False, entered, first)
        # a has its turn once it is in the list; the others cannot pass it.
        self.wait_for(entered, 1)
        blocked_b = self.spawn("b", False, entered, second)
        blocked_b.wait()
        blocked_c = self.spawn("c", False, entered, third)
        blocked_c.wait()
        self.assertEqual(entered, ["a"])
        first.set()
        self.wait_for(entered, 2)
        self.assertEqual(entered, ["a", "b"])
        second.set()
        self.wait_for(entered, 3)
        self.assertEqual(entered, ["a", "b", "c"])
        third.set()

    def wait_for(self, entered, count):
        """Returns when `entered` has `count` names. A regression that never
        gets there is a hang, which the test's Bazel timeout ends."""
        with self.turns:
            self.turns.wait_for(lambda: len(entered) >= count)

    def test_a_land_that_comes_later_enters_before_the_queued_claims(self):
        entered = []
        head, other, land = (threading.Event() for _ in range(3))
        self.spawn("head", False, entered, head)
        self.wait_for(entered, 1)
        blocked_other = self.spawn("other", False, entered, other)
        blocked_other.wait()
        # The land comes after "other" and is not behind it.
        self.spawn("land", True, entered, land)
        self.wait_for(entered, 2)
        self.assertEqual(entered, ["head", "land"])
        head.set()
        # "other" has the head of its queue now, and waits for the land.
        blocked_other.wait(gate_queue.LANDS_WAITING)
        self.assertEqual(entered, ["head", "land"])
        land.set()
        self.wait_for(entered, 3)
        self.assertEqual(entered, ["head", "land", "other"])
        other.set()

    def test_lands_enter_in_the_order_of_their_tickets(self):
        entered = []
        first, second = threading.Event(), threading.Event()
        self.spawn("l1", True, entered, first)
        self.wait_for(entered, 1)
        blocked = self.spawn("l2", True, entered, second)
        blocked.wait()
        self.assertEqual(entered, ["l1"])
        first.set()
        self.wait_for(entered, 2)
        second.set()

    def test_the_ticket_of_a_dead_claim_does_not_block(self):
        queue = os.path.join(self.directory, "queue")
        os.makedirs(queue)
        # A ticket file nobody holds: its owner is gone.
        dead = os.path.join(queue, "%012d" % 0)
        open(dead, "w", encoding="utf-8").close()
        entered = []
        release = threading.Event()
        release.set()
        self.spawn("a", False, entered, release)
        self.wait_for(entered, 1)
        self.join()
        self.assertFalse(os.path.exists(dead))

    def test_a_ticket_is_one_past_the_highest_name(self):
        queue = os.path.join(self.directory, "queue")
        os.makedirs(queue)
        with open(os.path.join(queue, "%012d" % 7), "w",
                  encoding="utf-8"):
            pass
        ticket = gate_queue._ticket(queue)
        self.addCleanup(ticket.close)
        self.assertEqual(os.path.basename(ticket.name), "%012d" % 8)

    def test_a_finished_claim_leaves_no_ticket(self):
        entered = []
        release = threading.Event()
        release.set()
        self.spawn("a", False, entered, release)
        self.join()
        self.assertEqual(
            os.listdir(os.path.join(self.directory, "queue")),
            [gate_queue.COUNTER_LOCK])

    def test_a_ticket_that_cannot_be_locked_is_closed_and_removed(self):
        queue = os.path.join(self.directory, "queue")
        real = fcntl.flock
        calls = []

        def flock(fd, operation):
            calls.append(fd)
            if len(calls) == 2:  # the counter lock goes first
                raise OSError("no lock")
            return real(fd, operation)

        before = len(os.listdir("/proc/self/fd"))
        with mock.patch.object(gate_queue.fcntl, "flock", flock):
            with self.assertRaises(OSError):
                gate_queue._ticket(queue)
        self.assertEqual(os.listdir(queue), [gate_queue.COUNTER_LOCK])
        self.assertEqual(len(os.listdir("/proc/self/fd")), before)

    def test_a_ticket_gone_since_the_listing_is_skipped(self):
        queue = os.path.join(self.directory, "queue")
        os.makedirs(queue)
        # The listing names tickets whose owners ended and removed them
        # before the claim opened them.
        with mock.patch.object(gate_queue.os, "listdir",
                               return_value=["%012d" % 1, "%012d" % 2]):
            gate_queue._wait_for_turn(queue, "%012d" % 9, fcntl.flock)


if __name__ == "__main__":
    unittest.main()
