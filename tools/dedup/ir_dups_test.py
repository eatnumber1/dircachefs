# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""`bazel run //tools/dedup:ir_dups -- --out FILE` writes the report to FILE.

Bazel runs the binary in its runfiles, so a relative FILE is the caller's
(BUILD_WORKING_DIRECTORY), not the runfiles'.
"""

import os
import tempfile
import unittest

import ir_dups


class IrDupsTest(unittest.TestCase):

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.report = os.path.join(self.dir.name, "report.txt")
        with open(self.report, "w") as f:
            f.write("0 groups of similar functions\n")

    def test_a_relative_out_is_relative_to_the_callers_directory(self):
        caller = os.path.join(self.dir.name, "caller")
        os.mkdir(caller)
        ir_dups.main(
            ["--report", self.report, "--out", "out.txt"],
            {"BUILD_WORKING_DIRECTORY": caller})
        with open(os.path.join(caller, "out.txt")) as f:
            self.assertEqual(f.read(), "0 groups of similar functions\n")

    def test_an_absolute_out_is_taken_as_it_is(self):
        out = os.path.join(self.dir.name, "abs.txt")
        ir_dups.main(["--report", self.report, "--out", out],
                     {"BUILD_WORKING_DIRECTORY": "/nonexistent"})
        with open(out) as f:
            self.assertEqual(f.read(), "0 groups of similar functions\n")

    def test_without_out_it_is_an_error(self):
        with self.assertRaises(SystemExit) as raised:
            ir_dups.main(["--report", self.report], {})
        self.assertEqual(raised.exception.code, 2)


if __name__ == "__main__":
    unittest.main()
