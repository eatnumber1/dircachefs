# SPDX-License-Identifier: MIT
"""Tests for deferred_launch.py: records, the sweep, cancel."""

import io
import os
import tempfile
import unittest

import deferred_launch

NOW = 1_000_000


class DeferredLaunchTest(unittest.TestCase):

    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.dir = os.path.join(temp.name, "deferred")
        self.started = []
        self.told = []

    def defer(self, entries=("agy/gemini-3",), at=NOW, **kwargs):
        return deferred_launch.defer(
            self.dir, ["foreman.py", "--model", "m"], "/lane", entries,
            "pool over its line", ["wake", "STATE"], at, **kwargs)

    def sweep(self, now=NOW + 10, gone=()):
        return deferred_launch.sweep(
            self.dir, now, lambda e: e in gone, self.started.append,
            lambda rec, message: self.told.append((rec["id"], message)))

    def test_a_deferred_launch_is_recorded_whole(self):
        ident = self.defer()

        (rec,) = deferred_launch.load(self.dir)

        self.assertEqual(rec["id"], ident)
        self.assertEqual(rec["argv"], ["foreman.py", "--model", "m"])
        self.assertEqual(rec["pools"], ["agy"])
        self.assertEqual(rec["notify"], ["wake", "STATE"])
        self.assertEqual(rec["reason"], "pool over its line")

    def test_a_record_does_not_expire(self):
        self.defer()

        self.sweep(now=NOW + 400 * 24 * 3600)

        self.assertEqual(len(self.started), 1)
        self.assertEqual(len(deferred_launch.load(self.dir)), 1)

    def test_the_oldest_record_of_a_pool_starts_first_and_one_per_sweep(self):
        late = self.defer(at=NOW + 5)
        early = self.defer(at=NOW)

        result = self.sweep()

        self.assertEqual(result, [(early, "tried"), (late, "waits")])
        self.assertEqual([r["id"] for r in self.started], [early])

    def test_records_of_other_pools_each_start(self):
        self.defer(entries=("agy/gemini-3",))
        self.defer(entries=("opencode-go/glm",), at=NOW + 1)

        self.sweep()

        self.assertEqual(len(self.started), 2)

    def test_not_before_holds_a_record(self):
        ident = self.defer(not_before=NOW + 100)

        self.assertEqual(self.sweep(now=NOW + 10), [(ident, "not yet")])
        self.assertEqual(self.started, [])
        self.assertEqual(self.sweep(now=NOW + 100), [(ident, "tried")])

    def test_an_entry_that_left_the_chains_ends_the_record_and_tells(self):
        ident = self.defer()

        result = self.sweep(gone=("agy/gemini-3",))

        self.assertEqual(result, [(ident, "ended")])
        self.assertEqual(deferred_launch.load(self.dir), [])
        self.assertEqual(self.started, [])
        self.assertIn("agy/gemini-3", self.told[0][1])

    def test_cancel_removes_the_record_and_tells(self):
        ident = self.defer()
        told = []
        deferred_launch.tell_launcher = lambda rec, msg: told.append(msg)
        self.addCleanup(setattr, deferred_launch, "tell_launcher",
                        deferred_launch.tell_launcher)

        code = deferred_launch.main(["--dir", self.dir, "cancel", ident],
                                    out=io.StringIO(), err=io.StringIO())

        self.assertEqual(code, 0)
        self.assertEqual(deferred_launch.load(self.dir), [])
        self.assertIn("cancelled", told[0])

    def test_cancel_of_an_unknown_id_fails(self):
        err = io.StringIO()

        code = deferred_launch.main(["--dir", self.dir, "cancel", "nope"],
                                    out=io.StringIO(), err=err)

        self.assertEqual(code, 1)
        self.assertIn("nope", err.getvalue())

    def test_a_file_that_is_not_a_record_is_skipped(self):
        self.defer()
        with open(os.path.join(self.dir, "junk.json"), "w") as f:
            f.write("{")

        self.assertEqual(len(deferred_launch.load(self.dir)), 1)

    def test_update_reason_keeps_the_record(self):
        ident = self.defer()

        deferred_launch.update_reason(self.dir, ident, "still full", NOW + 9)

        (rec,) = deferred_launch.load(self.dir)
        self.assertEqual(rec["reason"], "still full")
        self.assertEqual(rec["since"], NOW)


if __name__ == "__main__":
    unittest.main()
