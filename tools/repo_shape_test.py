# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Repository-shape rules over the real source tree (plan step 26.13).

The tree is found through the real path of MODULE.bazel (a symlink into the
workspace). Bazel cannot declare "every directory of third_party" as inputs,
so the target is tagged `external` (never served from the test cache).

argv: anchor=<MODULE.bazel> test_graph=<//tools:test_graph> RepoShapeTest.
The second is the graph of every test, which host_tests_kernel_layer and
mechanized_labels read.

//tools:shipped_sources_test runs the other class of this file, whose checks
read files Bazel does declare, so it runs on an executor and is served from the
cache: argv root=. (its runfiles) shipped_sources=<//dcfs:shipped_sources>
ShippedSourcesTest. The manifest lists the shipped binaries' C and C++ sources,
which approved_settings and fds_never_paths read from the runfiles.
"""

import concurrent.futures
import multiprocessing
import os
import sys
import unittest

import repo_shape

ROOT = {}
# The `cpu:` tag of //tools:repo_shape_test is the same number.
CHECKS_AT_A_TIME = 6


def problems_of(index):
    """The problems the check at `index` finds, in a process of its own."""
    return repo_shape.CHECKS[index](ROOT["root"])


class RepoShapeTest(unittest.TestCase):

    def test_every_check_is_clean(self):
        # The checks share nothing, and each reads the tree again: one after
        # another they took 184 s of a loaded machine, six at a time 27 s
        # (2026-12-23). A process that dies raises here (BrokenProcessPool).
        with concurrent.futures.ProcessPoolExecutor(
                CHECKS_AT_A_TIME,
                mp_context=multiprocessing.get_context("fork")) as pool:
            running = [(check.__name__, pool.submit(problems_of, index))
                       for index, check in enumerate(repo_shape.CHECKS)]
            for name, future in running:
                with self.subTest(check=name):
                    problems = future.result()
                    self.assertEqual([], problems, "\n".join(problems))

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
        if arg.startswith("anchor="):
            ROOT["root"] = os.path.dirname(
                os.path.realpath(arg[len("anchor="):]))
        elif arg.startswith("root="):
            ROOT["root"] = arg[len("root="):]
        elif arg.startswith("shipped_sources="):
            ROOT["shipped_sources"] = arg[len("shipped_sources="):]
        elif arg.startswith("test_graph="):
            ROOT["test_graph"] = arg[len("test_graph="):]
        else:
            rest.append(arg)
    unittest.main(argv=[sys.argv[0]] + rest)


if __name__ == "__main__":
    main()
