# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Repository-shape rules over the source tree (plan step 26.13).

//tools:repo_shape_test reads the tree from the runfiles: root=. and
files=<//tools:all_files_manifest>, the names of the tracked files (their
content only for the kinds in tools/tree_files.bzl CONTENT_FILES), which
repo_shape.declare_files makes the checks' tree (no git, no real checkout), so
it runs on an executor and is served from the cache. argv: root=. files=...
RepoShapeTest.

//tools:shipped_sources_test runs the other class of this file: argv root=.
(its runfiles) shipped_sources=<//dcfs:shipped_sources> ShippedSourcesTest.
The manifest lists the shipped binaries' C and C++ sources, which
approved_settings and fds_never_paths read from the runfiles.
"""

import sys
import unittest

import repo_shape

ROOT = {}


class RepoShapeTest(unittest.TestCase):

    def test_every_check_is_clean(self):
        self.assertEqual([], repo_shape.all_problems(ROOT["root"]))


class ShippedSourcesTest(unittest.TestCase):

    def test_every_setting_is_approved(self):
        sources = repo_shape.shipped_sources(ROOT["shipped_sources"])
        self.assertTrue(sources)
        self.assertEqual(
            [], repo_shape.approved_settings(ROOT["root"], sources))

    def test_no_unlisted_function_resolves_a_path(self):
        sources = repo_shape.shipped_sources(ROOT["shipped_sources"])
        self.assertTrue(sources)
        self.assertEqual(
            [], repo_shape.fds_never_paths(ROOT["root"], sources))


def main():
    rest = []
    for arg in sys.argv[1:]:
        if arg.startswith("root="):
            ROOT["root"] = arg[len("root="):]
        elif arg.startswith("files="):
            repo_shape.declare_files(ROOT["root"], arg[len("files="):])
        elif arg.startswith("shipped_sources="):
            ROOT["shipped_sources"] = arg[len("shipped_sources="):]
        elif arg.startswith("test_graph="):
            ROOT["test_graph"] = arg[len("test_graph="):]
        else:
            rest.append(arg)
    unittest.main(argv=[sys.argv[0]] + rest)


if __name__ == "__main__":
    main()
