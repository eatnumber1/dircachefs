# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Repository-shape rules over the real source tree (plan step 26.13).

The tree is found through the real path of MODULE.bazel (a symlink into the
workspace). Bazel cannot declare "every directory of third_party" as inputs,
so the target is tagged `external` (never served from the test cache).

argv: anchor=<MODULE.bazel> shipped_sources=<//dcfs:shipped_sources>. The
second is the manifest of the shipped binaries' C and C++ sources, which
approved_settings reads (from the runfiles, so the test is run from there).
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
                problems = check(ROOT["root"])
                self.assertEqual([], problems)

    def test_every_setting_is_approved(self):
        sources = repo_shape.shipped_sources(ROOT["shipped_sources"])
        self.assertTrue(sources)
        self.assertEqual(
            [], repo_shape.approved_settings(ROOT["root"], sources))


def main():
    rest = []
    for arg in sys.argv[1:]:
        if arg.startswith("anchor="):
            ROOT["root"] = os.path.dirname(
                os.path.realpath(arg[len("anchor="):]))
        elif arg.startswith("shipped_sources="):
            ROOT["shipped_sources"] = arg[len("shipped_sources="):]
        else:
            rest.append(arg)
    unittest.main(argv=[sys.argv[0]] + rest)


if __name__ == "__main__":
    main()
