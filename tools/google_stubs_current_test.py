# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The stub rule files of the real tree are current with the pinned Google
guides (tools/google_stubs.py).

argv: anchor=<the root BUILD.bazel> (the workspace is its directory) and
pinned=<cppguide.html of the pinned archive>.
"""

import os
import sys
import unittest

import google_stubs

PATHS = {}


class StubsCurrentTest(unittest.TestCase):

    def test_every_section_has_its_current_stub(self):
        pinned = os.path.dirname(os.path.abspath(PATHS["pinned"]))
        problems = google_stubs.generate(PATHS["root"], pinned)[1]
        self.assertEqual([], problems)
        self.assertEqual(
            [], google_stubs.stale(PATHS["root"], pinned),
            "a stub is stale; fix: bazel run //tools:google_stubs -- --write")


def main():
    rest = []
    for arg in sys.argv[1:]:
        if arg.startswith("anchor="):
            PATHS["root"] = os.path.dirname(
                os.path.abspath(arg[len("anchor="):]))
        elif arg.startswith("pinned="):
            PATHS["pinned"] = arg[len("pinned="):]
        else:
            rest.append(arg)
    unittest.main(argv=[sys.argv[0]] + rest)


if __name__ == "__main__":
    main()
