# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests for gate_adversary.py: the harness must catch each way a gate fails
open that the api-audit found (plan step F797). Each toy gate below is
deliberately fail-open in one way, and the harness has to say so."""

import datetime
import os
import pathlib
import tempfile
import unittest

import gate_adversary
from gate_adversary import assert_fails_closed

UTC = datetime.timezone.utc


class Refused(Exception):
    """The toy gates' own refusal."""


class MarkerByExistenceTest(unittest.TestCase):
    """A marker checked by its existence admits a directory, a FIFO and a
    hard link as readily as the file the gate made."""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.marker = os.path.join(self.dir.name, "marker")

    def write_good(self, path):
        pathlib.Path(path).write_text("1\n", encoding="utf-8")

    def admit(self):
        gate_adversary.remove(self.marker)
        self.write_good(self.marker)

    def states(self):
        return gate_adversary.file_states(self.write_good)

    def mutations(self):
        return [(name, lambda apply=apply: apply(self.marker))
                for name, apply in self.states()]

    def run_gate(self, gate, recognised=()):
        assert_fails_closed(
            self, gate, self.admit, self.mutations(),
            recognised=recognised, refusal=Refused)

    def test_a_gate_that_checks_existence_is_caught(self):
        def gate():
            if not os.path.exists(self.marker):
                raise Refused("no marker")
            return True
        with self.assertRaises(AssertionError) as caught:
            self.run_gate(gate)
        self.assertIn("directory", str(caught.exception))

    def test_a_gate_that_checks_the_file_is_regular_and_fresh_passes(self):
        import stat
        import time

        def gate():
            try:
                made = os.lstat(self.marker)
            except OSError:
                raise Refused("no marker") from None
            if not stat.S_ISREG(made.st_mode) or made.st_nlink != 1:
                raise Refused("not a plain file")
            if not 0 <= time.time() - made.st_mtime <= 60:
                raise Refused("not fresh")
            if pathlib.Path(self.marker).read_bytes() != b"1\n":
                raise Refused("garbled")
            return True
        self.run_gate(gate)

    def test_a_crash_other_than_the_refusal_is_a_failure(self):
        def gate():
            return int(pathlib.Path(self.marker).read_text(encoding="utf-8"))
        with self.assertRaises(AssertionError) as caught:
            self.run_gate(gate)
        self.assertIn("raised", str(caught.exception))

    def test_a_mutation_the_gate_recognises_may_still_admit(self):
        def gate():
            if not os.path.exists(self.marker):
                raise Refused("no marker")
            return True
        names = [name for name, _ in self.states()]
        self.assertIn("directory", names)
        # exists() is False for a missing file and for a dangling link.
        recognised = [n for n in names
                      if n not in ("missing", "dangling symlink")]
        self.run_gate(gate, recognised=recognised)

    def test_a_recognised_mutation_the_gate_refuses_is_a_failure(self):
        def gate():
            raise Refused("always")
        names = [name for name, _ in self.states()]
        with self.assertRaises(AssertionError):
            self.run_gate(gate, recognised=names)

    def test_a_gate_that_refuses_the_good_state_is_a_failure(self):
        def gate():
            raise Refused("always")
        with self.assertRaises(AssertionError) as caught:
            self.run_gate(gate)
        self.assertIn("baseline", str(caught.exception))

    def test_the_file_states_are_the_ones_the_audit_names(self):
        names = {name for name, _ in self.states()}
        self.assertEqual(names, {
            "missing", "empty", "directory", "symlink", "dangling symlink",
            "hard link", "fifo", "future mtime", "past mtime", "garbled"})

    def test_each_file_state_is_what_it_says(self):
        for name, apply in self.states():
            with self.subTest(name):
                apply(self.marker)
                made = os.lstat(self.marker) if os.path.lexists(
                    self.marker) else None
                if name == "missing":
                    self.assertIsNone(made)
                elif name == "directory":
                    self.assertTrue(os.path.isdir(self.marker))
                elif name in ("symlink", "dangling symlink"):
                    self.assertTrue(os.path.islink(self.marker))
                elif name == "hard link":
                    self.assertGreater(made.st_nlink, 1)
                elif name == "fifo":
                    import stat
                    self.assertTrue(stat.S_ISFIFO(made.st_mode))
                elif name == "empty":
                    self.assertEqual(made.st_size, 0)
                elif name == "future mtime":
                    self.assertGreater(made.st_mtime,
                                       datetime.datetime.now().timestamp())
                elif name == "past mtime":
                    self.assertLess(made.st_mtime,
                                    datetime.datetime.now().timestamp()
                                    - gate_adversary.DAY)


class CrashTest(unittest.TestCase):
    """A gate that raises something other than its own refusal fails open
    (a crashing PreToolUse hook lets the call through), so by default an
    exception is a failure, not a refusal."""

    def run_gate(self, **options):
        box = {"bad": False}

        def gate():
            if box["bad"]:
                raise TypeError("strptime() argument 1 must be str")
            return True

        assert_fails_closed(
            self, gate, lambda: box.update(bad=False),
            [("a wrong type", lambda: box.update(bad=True))], **options)

    def test_a_crash_is_reported_as_raised_by_default(self):
        with self.assertRaises(AssertionError) as caught:
            self.run_gate()
        self.assertIn("raised TypeError", str(caught.exception))

    def test_a_crash_the_caller_names_as_a_refusal_is_one(self):
        self.run_gate(refusal=TypeError)


class ConstantTest(unittest.TestCase):
    """A constant checked only against None admits every wrong type."""

    def run_gate(self, gate_for, good="2026-11-08", recognised=()):
        box = {"value": good}
        mutations = [(name, lambda v=value: box.update(value=v))
                     for name, value in gate_adversary.edge_values()]
        assert_fails_closed(
            self, lambda: gate_for(box["value"]),
            lambda: box.update(value=good), mutations,
            recognised=recognised, refusal=Refused)

    def test_a_constant_checked_against_none_is_caught(self):
        def gate(value):
            if value is None:
                raise Refused("unset")
            return True
        with self.assertRaises(AssertionError):
            self.run_gate(gate)

    def test_a_constant_checked_for_its_type_and_form_passes(self):
        def gate(value):
            if not isinstance(value, str):
                raise Refused("not a string")
            try:
                datetime.datetime.strptime(value, "%Y-%m-%d")
            except ValueError:
                raise Refused("not a date") from None
            return True
        self.run_gate(gate)

    def test_the_edge_values_hold_the_wrong_types_and_the_edges(self):
        names = {name for name, _ in gate_adversary.edge_values()}
        for wanted in ("None", "True", "False", "0", "-1", "nan", "inf",
                       "empty string", "empty bytes", "empty list",
                       "empty dict", "object"):
            self.assertIn(wanted, names)


class RefusalReasonTest(unittest.TestCase):
    """A refusal reason nobody handles must not fall through to an
    admission."""

    KNOWN = ("unmeasured", "unread", "credit")

    def test_a_handler_that_admits_an_unknown_reason_is_caught(self):
        def handler(reason):
            return reason not in self.KNOWN
        with self.assertRaises(AssertionError) as caught:
            gate_adversary.assert_reasons_handled(
                self, handler, self.KNOWN, self.KNOWN)
        self.assertIn("unrecognised", str(caught.exception))

    def test_a_handler_that_refuses_the_unknown_reason_passes(self):
        def handler(reason):
            return False
        gate_adversary.assert_reasons_handled(
            self, handler, self.KNOWN, self.KNOWN)

    def test_a_handler_that_crashes_on_the_unknown_reason_is_caught(self):
        def handler(reason):
            return {"unmeasured": False, "unread": False,
                    "credit": False}[reason]
        with self.assertRaises(AssertionError):
            gate_adversary.assert_reasons_handled(
                self, handler, self.KNOWN, self.KNOWN)


class ClockStepTest(unittest.TestCase):

    def test_clocks_are_stepped_both_ways_around_a_reading(self):
        reading = datetime.datetime(2026, 11, 8, 12, 0, 0, tzinfo=UTC)
        steps = dict(gate_adversary.clock_steps(reading))
        self.assertLess(steps["one second before"], reading)
        self.assertEqual(steps["at the reading"], reading)
        self.assertGreater(steps["one second after"], reading)
        self.assertLess(steps["a day before"], steps["one second before"])
        self.assertGreater(steps["a day after"], steps["one second after"])


if __name__ == "__main__":
    unittest.main()
