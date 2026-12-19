# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Repository-shape rules over the real source tree (plan step 26.13).

The tree is found through the real path of MODULE.bazel (a symlink into the
workspace). Bazel cannot declare "every directory of third_party" as inputs,
so the target is tagged `external` (never served from the test cache).

argv: anchor=<MODULE.bazel> shipped_sources=<//dcfs:shipped_sources>
test_graph=<//tools:test_graph>. The second is the manifest of the shipped
binaries' C and C++ sources, which approved_settings and fds_never_paths
read (from the runfiles, so the test is run from there); the third is the
graph of every test, which host_tests_kernel_layer and mechanized_labels
read.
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
                self.assertEqual([], problems, "\n".join(problems))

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

    def test_no_unlisted_host_test_links_the_kernel_layer(self):
        graph = repo_shape.query_graph(ROOT["test_graph"])
        self.assertTrue(graph)
        self.assertEqual(
            [], repo_shape.host_tests_kernel_layer(ROOT["root"], graph))

    def test_every_mechanized_label_names_a_check(self):
        graph = repo_shape.query_graph(ROOT["test_graph"])
        self.assertTrue(graph)
        self.assertEqual(
            [], repo_shape.mechanized_labels(ROOT["root"], graph))


    def test_no_library_source_defines_main_and_names_a_flag(self):
        graph = repo_shape.query_graph(ROOT["test_graph"])
        self.assertTrue(graph)
        self.assertEqual([], repo_shape.library_defines_main(
            ROOT["root"], graph))


def main():
    rest = []
    for arg in sys.argv[1:]:
        if arg.startswith("anchor="):
            ROOT["root"] = os.path.dirname(
                os.path.realpath(arg[len("anchor="):]))
        elif arg.startswith("shipped_sources="):
            ROOT["shipped_sources"] = arg[len("shipped_sources="):]
        elif arg.startswith("test_graph="):
            ROOT["test_graph"] = arg[len("test_graph="):]
        else:
            rest.append(arg)
    unittest.main(argv=[sys.argv[0]] + rest)


if __name__ == "__main__":
    main()
