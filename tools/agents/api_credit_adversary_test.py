# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""api_credit's gates under attack (plan step F797): each must refuse every
state of its marker, constant and clock that it does not recognise
(gate_adversary.py), and fail with CreditError, not another exception."""

import datetime
import os
import pathlib
import tempfile
import unittest
from unittest import mock

import api_credit
import gate_adversary
import hermetic_home

UTC = datetime.timezone.utc

setUpModule = hermetic_home.set_up_module
tearDownModule = hermetic_home.tear_down_module


def at(text):
    return datetime.datetime.strptime(
        text, "%Y-%m-%dT%H:%M:%SZ").replace(tzinfo=UTC)


class LedgerTest(unittest.TestCase):

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.ledger = os.path.join(self.dir.name, "ledger.jsonl")


class MeasuredMarkerTest(LedgerTest):
    """`measured` is open on a fresh measuring marker alone: a regular file
    with one link."""

    def marker(self):
        return self.ledger + api_credit.MEASURING_SUFFIX

    def touch(self, path):
        pathlib.Path(path).write_bytes(b"")

    def test_only_a_fresh_regular_single_link_marker_opens_it(self):
        patch = mock.patch.object(api_credit, "LAG_SETTLE_MEASURED", None)
        patch.start()
        self.addCleanup(patch.stop)
        # The marker's content is never read, so an empty or garbled file
        # is as good as the one made here.
        recognised = ("empty", "garbled")
        states = gate_adversary.file_states(self.touch)
        mutations = [(name, lambda apply=apply: apply(self.marker()))
                     for name, apply in states]
        gate_adversary.assert_fails_closed(
            self,
            lambda: api_credit.measured(self.ledger),
            lambda: (gate_adversary.remove(self.marker()),
                     self.touch(self.marker())),
            mutations, recognised=recognised)


class MeasuredConstantTest(LedgerTest):
    """With no marker, `measured` is open on LAG_SETTLE_MEASURED being a
    date, and on nothing else."""

    def test_only_a_date_opens_it(self):
        box = {"value": "2026-11-08"}

        def gate():
            with mock.patch.object(api_credit, "LAG_SETTLE_MEASURED",
                                   box["value"]):
                return api_credit.measured(self.ledger)

        mutations = [(name, lambda v=value: box.update(value=v))
                     for name, value in gate_adversary.edge_values()]
        mutations.append(("a date with a time",
                          lambda: box.update(value="2026-11-08T00:00:00")))
        mutations.append(("a date with a space",
                          lambda: box.update(value="2026-11-08 ")))
        gate_adversary.assert_fails_closed(
            self, gate, lambda: box.update(value="2026-11-08"), mutations)


class ClockTest(LedgerTest):
    """A clock behind the Console's reading admits nothing."""

    READ_AT = at("2026-11-08T12:00:00Z")
    WINDOW = (at("2026-11-07T01:46:14Z"), at("2026-12-10T00:00:00Z"))

    def test_remaining_and_unread_refuse_a_clock_behind_the_reading(self):
        api_credit.record_reading(
            self.ledger, *self.WINDOW, 150_000_000, self.READ_AT)
        steps = gate_adversary.clock_steps(self.READ_AT)
        for gate_name in ("remaining_micro", "unread_micro"):
            with self.subTest(gate_name):
                box = {"now": at("2026-11-08T14:00:00Z")}

                def gate(gate_name=gate_name, box=box):
                    getattr(api_credit, gate_name)(self.ledger, box["now"])
                    return True

                mutations = [(name, lambda t=when: box.update(now=t))
                             for name, when in steps]
                gate_adversary.assert_fails_closed(
                    self, gate,
                    lambda box=box: box.update(
                        now=at("2026-11-08T14:00:00Z")),
                    mutations,
                    recognised=("at the reading", "one second after",
                                "a day after"),
                    refusal=api_credit.CreditError)

    def test_unread_counts_from_the_confirmed_reading_not_the_latest(self):
        # A cost inside the settle time before a reading leaves it
        # unconfirmed, so the unread count runs from the earlier reading: a
        # clock between the two is fine for it and not for remaining_micro.
        confirmed = self.READ_AT - datetime.timedelta(hours=2)
        api_credit.record_reading(
            self.ledger, *self.WINDOW, 150_000_000, confirmed)
        api_credit.record(
            self.ledger,
            self.READ_AT - datetime.timedelta(
                seconds=api_credit.LAG_SETTLE_SECONDS // 2),
            "m", 1.0, "r")
        api_credit.record_reading(
            self.ledger, *self.WINDOW, 149_000_000, self.READ_AT)
        self.assertEqual(api_credit.confirmed_at(self.ledger), confirmed)
        recognised = {
            "remaining_micro": ("at the reading", "one second after",
                                "a day after"),
            "unread_micro": ("one second before", "at the reading",
                             "one second after", "a day after"),
        }
        for gate_name in ("remaining_micro", "unread_micro"):
            with self.subTest(gate_name):
                box = {"now": at("2026-11-08T14:00:00Z")}

                def gate(gate_name=gate_name, box=box):
                    getattr(api_credit, gate_name)(self.ledger, box["now"])
                    return True

                mutations = [(name, lambda t=when: box.update(now=t))
                             for name, when
                             in gate_adversary.clock_steps(self.READ_AT)]
                before = confirmed - datetime.timedelta(seconds=1)
                mutations.append(
                    ("a second before the confirmed reading",
                     lambda before=before: box.update(now=before)))
                gate_adversary.assert_fails_closed(
                    self, gate,
                    lambda box=box: box.update(
                        now=at("2026-11-08T14:00:00Z")),
                    mutations, recognised=recognised[gate_name],
                    refusal=api_credit.CreditError)


if __name__ == "__main__":
    unittest.main()
