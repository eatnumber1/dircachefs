# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Repository-shape rules over the real source tree (plan step 26.13).

The tree is found through the real path of MODULE.bazel (a symlink into the
workspace). Bazel cannot declare "every directory of third_party" as inputs,
so the target is tagged `external` (never served from the test cache).

argv: anchor=<MODULE.bazel> and pinned=<cppguide.html of the pinned archive>,
the way tools/google_stubs_current_test.py gets the archive: as Bazel data,
whose runfiles path is the one explicit way a tool gets the pinned guides
(repo_shape looks for them nowhere).
"""

import os
import sys
import unittest

import repo_shape

ROOT = {}


class RepoShapeTest(unittest.TestCase):

    def test_every_check_is_clean(self):
        for check in repo_shape.CHECKS:
            with self.subTest(check=check.__name__):
                if check is repo_shape.stub_source_anchor:
                    problems = check(ROOT["root"], ROOT["pinned"])
                else:
                    problems = check(ROOT["root"])
                self.assertEqual([], problems)


def main():
    rest = []
    for arg in sys.argv[1:]:
        if arg.startswith("anchor="):
            ROOT["root"] = os.path.dirname(
                os.path.realpath(arg[len("anchor="):]))
        elif arg.startswith("pinned="):
            ROOT["pinned"] = os.path.dirname(
                os.path.realpath(arg[len("pinned="):]))
        else:
            rest.append(arg)
    unittest.main(argv=[sys.argv[0]] + rest)


if __name__ == "__main__":
    main()
