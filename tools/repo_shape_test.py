# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Repository-shape rules over the source tree (plan step 26.13).

//tools:repo_shape_test reads the tree from the runfiles: root=. and
files=<//tools:all_files_manifest>, the names of the tracked files (their
content only for the kinds in tools/tree_files.bzl CONTENT_FILES), which
repo_shape.declare_files makes the checks' tree (no git, no real checkout), so
it runs on an executor and is served from the cache. test_graph=<//tools:
test_graph> is the graph of every test, which host_tests_kernel_layer and
mechanized_labels read. bedrock_files=<//tools:bedrock_tree> lists bedrock's
files, whose matchers a rule may name. argv: root=. files=... test_graph=...
bedrock_files=... RepoShapeTest.

//tools:repo_shape_local_test runs RepoShapeLocalTest, the checks that ask git
for its index or open every tracked file (LOCAL_CHECKS), over the real
checkout, found through the real path of MODULE.bazel (a symlink into the
workspace): argv anchor=<MODULE.bazel>
RepoShapeLocalTest. It is tagged `external` (never served from the test cache).

//tools:shipped_sources_test runs the other class of this file: argv root=.
(its runfiles) shipped_sources=<//dcfs:shipped_sources> ShippedSourcesTest.
The manifest lists the shipped binaries' C and C++ sources, which
approved_settings and fds_never_paths read from the runfiles.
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


class RepoShapeLocalTest(unittest.TestCase):

    def test_every_local_check_is_clean(self):
        for check in repo_shape.LOCAL_CHECKS:
            with self.subTest(check=check.__name__):
                problems = check(ROOT["root"])
                self.assertEqual([], problems, "\n".join(problems))


class RepoShapeTest(unittest.TestCase):

    def test_every_check_is_clean(self):
        # The checks share nothing, and each reads the tree again: one after
        # another they took 184 s of a loaded machine, six at a time 27 s
        # (2026-12-23). A process that dies raises here (BrokenProcessPool).
        with concurrent.futures.ProcessPoolExecutor(
                CHECKS_AT_A_TIME,
                mp_context=multiprocessing.get_context("fork")) as pool:
            running = [(check.__name__, pool.submit(problems_of, index))
                       for index, check in enumerate(repo_shape.CHECKS)
                       if check not in repo_shape.LOCAL_CHECKS]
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
        with open(ROOT["bedrock_files"], encoding="utf-8") as f:
            bedrock_files = set(f.read().splitlines())
        self.assertTrue(bedrock_files)
        self.assertEqual([], repo_shape.mechanized_labels(
            ROOT["root"], graph, bedrock_files))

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
        elif arg.startswith("files="):
            repo_shape.declare_files(ROOT["root"], arg[len("files="):])
        elif arg.startswith("shipped_sources="):
            ROOT["shipped_sources"] = arg[len("shipped_sources="):]
        elif arg.startswith("test_graph="):
            ROOT["test_graph"] = arg[len("test_graph="):]
        elif arg.startswith("bedrock_files="):
            ROOT["bedrock_files"] = arg[len("bedrock_files="):]
        else:
            rest.append(arg)
    unittest.main(argv=[sys.argv[0]] + rest)


if __name__ == "__main__":
    main()
