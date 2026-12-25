# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests of scope_graph: the files to mutate, from the build graph."""

import json
import unittest

import scope_graph


def rule(name, kind, srcs=(), hdrs=(), testonly=False):
    attrs = [{"name": "srcs", "stringListValue": list(srcs)},
             {"name": "hdrs", "stringListValue": list(hdrs)},
             {"name": "testonly", "booleanValue": testonly}]
    return json.dumps({"type": "RULE", "rule": {
        "name": name, "ruleClass": kind, "attribute": attrs}})


QUERY = "\n".join([
    rule("//dcfs:a", "cc_library", ["//dcfs:a.cc"], ["//dcfs:a.h"]),
    rule("//dcfs:main", "cc_binary", ["//dcfs:main.cc"]),
    rule("//dcfs:a_test_bin", "cc_binary", ["//dcfs:a_test.cc"], [], True),
    rule("//dcfs:b_test", "cc_test", ["//dcfs:b_test.cc"]),
    rule("//dcfs/testonly:t", "cc_library", ["//dcfs/testonly:t.cc"], [],
         True),
    rule("//dcfs:only_hdrs", "cc_library", [],
         ["//dcfs:inline.h", "//dcfs:lonely.h"]),
    rule("//dcfs:gen", "cc_library", ["@absl//absl:x.cc", "//dcfs:a.cc"]),
])
FILES = ["dcfs/a.cc", "dcfs/a.h", "dcfs/main.cc", "dcfs/a_test.cc",
         "dcfs/b_test.cc", "dcfs/testonly/t.cc", "dcfs/inline.h",
         "dcfs/lonely.h", "dcfs/new_file.cc", "dcfs/README.md"]
TREE = {
    "dcfs/a.cc": b'#include "dcfs/a.h"\n',
    "dcfs/a.h": b'#include "dcfs/inline.h"\n',
    "dcfs/main.cc": b'#include "dcfs/inline.h"\n#include "dcfs/a.h"\n',
}


class ScopeGraphTest(unittest.TestCase):

    def entries(self, prefix=""):
        return scope_graph.entries_for(
            scope_graph.rules_from(QUERY), FILES, prefix, TREE.get)

    def test_shipped_files_come_with_the_rule_that_owns_them(self):
        entries, _ = self.entries()
        self.assertEqual(
            [(e["file"], e["target"]) for e in entries],
            [("dcfs/a.cc", "//dcfs:a"), ("dcfs/a.h", "//dcfs:a"),
             ("dcfs/inline.h", "//dcfs:a"), ("dcfs/main.cc", "//dcfs:main")])

    def test_a_header_is_dumped_with_a_source_that_includes_it(self):
        entries, _ = self.entries()
        by_file = {e["file"]: e for e in entries}
        self.assertEqual(by_file["dcfs/a.h"]["compile_source"], "dcfs/a.cc")
        self.assertEqual(by_file["dcfs/a.cc"]["compile_source"], "dcfs/a.cc")

    def test_a_header_without_a_source_of_its_library_takes_the_first(self):
        # inline.h is included by main.cc and, through a.h, by a.cc: the
        # order is by rule name, so //dcfs:a, with that rule's own compile
        # command (its own include path), not the owner's.
        entries, _ = self.entries()
        by_file = {e["file"]: e for e in entries}
        self.assertEqual(by_file["dcfs/inline.h"]["compile_source"],
                         "dcfs/a.cc")
        self.assertEqual(by_file["dcfs/inline.h"]["target"], "//dcfs:a")
        self.assertEqual(by_file["dcfs/inline.h"]["owner"],
                         "//dcfs:only_hdrs")

    def test_the_order_does_not_depend_on_the_order_of_the_rules(self):
        rules = scope_graph.rules_from(QUERY)
        found = scope_graph.includer_of(
            "dcfs/inline.h", list(reversed(rules)), TREE.get)
        self.assertEqual((found[0]["name"], found[1]),
                         ("//dcfs:a", "dcfs/a.cc"))

    def test_the_own_library_comes_before_the_others(self):
        rules = scope_graph.rules_from(QUERY)
        found = scope_graph.includer_of("dcfs/a.h", rules, TREE.get)
        self.assertEqual((found[0]["name"], found[1]),
                         ("//dcfs:a", "dcfs/a.cc"))

    def test_tests_and_testonly_files_are_out_without_a_problem(self):
        entries, problems = self.entries()
        out = {e["file"] for e in entries} | {p for p, _ in problems}
        for path in ("dcfs/a_test.cc", "dcfs/b_test.cc",
                     "dcfs/testonly/t.cc", "dcfs/README.md"):
            self.assertNotIn(path, out)

    def test_a_file_no_rule_owns_is_named(self):
        _, problems = self.entries()
        self.assertIn("dcfs/new_file.cc", [p for p, _ in problems])
        self.assertIn("no rule owns it", dict(problems)["dcfs/new_file.cc"])

    def test_a_header_no_source_includes_is_named(self):
        _, problems = self.entries()
        self.assertIn("no source", dict(problems)["dcfs/lonely.h"])
        self.assertNotIn("dcfs/inline.h", dict(problems))

    def test_every_file_is_an_entry_a_problem_or_a_test(self):
        entries, problems = self.entries()
        named = {e["file"] for e in entries} | {p for p, _ in problems}
        tests = {"dcfs/a_test.cc", "dcfs/b_test.cc", "dcfs/testonly/t.cc"}
        sources = {f for f in FILES if f.endswith((".cc", ".h"))}
        self.assertEqual(sources, named | tests)

    def test_a_prefix_keeps_the_files_that_start_with_it(self):
        entries, problems = self.entries("dcfs/a.")
        self.assertEqual([e["file"] for e in entries],
                         ["dcfs/a.cc", "dcfs/a.h"])
        self.assertEqual(problems, [])

    def test_a_label_of_another_repository_is_not_a_file(self):
        self.assertIsNone(scope_graph.label_path("@absl//absl:x.cc"))
        self.assertEqual(scope_graph.label_path("//dcfs/testonly:t.cc"),
                         "dcfs/testonly/t.cc")


if __name__ == "__main__":
    unittest.main()
