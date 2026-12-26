# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Two builds of the report over a small subset give the same bytes.

The subset is //bedrock:syscalls and //bedrock:syscalls_process; the two reports
are two ir_dups_report rules over the same modules, so each runs its own
llvm-link, llvm-sim and report action (the compiles are shared, which Bazel
caches by their inputs).
"""

import re
import sys
import unittest

FIRST = None
SECOND = None


def read(path):
    with open(path, "rb") as f:
        return f.read()


class SubsetTest(unittest.TestCase):

    def test_the_subset_has_a_group(self):
        self.assertRegex(
            read(FIRST).decode(), re.compile(r"^[1-9]\d* groups?\b"))

    def test_two_builds_give_identical_bytes(self):
        self.assertEqual(read(FIRST), read(SECOND))


if __name__ == "__main__":
    FIRST, SECOND = sys.argv[1:3]
    del sys.argv[1:3]
    unittest.main()
