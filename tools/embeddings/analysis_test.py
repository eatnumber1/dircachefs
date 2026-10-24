# SPDX-License-Identifier: MIT
"""Tests for the helpers of common, rules and derive_queries (step 25.27).

The tests of use a and use c are in the model half, which is not on main
(see tools/embeddings/README.md)."""

import os
import tempfile
import unittest

import common
import derive_queries
import rules

RULE_FILE = """---
id: rule-demo
title: Demo rule
section: 1.9
---

**Demo.** Use `std::move` and `Foo()` here.

- A bullet that is long enough to count.
"""


def fake_rule(topic, name, title, section=""):
    return {"id": "%s/%s" % (topic, name), "topic": topic, "name": name,
            "title": title, "section": section, "body": "", "text": title}


class RulesTest(unittest.TestCase):
    def test_parse_front_matter(self):
        fields, body = rules.parse(RULE_FILE)
        self.assertEqual(fields["section"], "1.9")
        self.assertIn("**Demo.**", body)
        self.assertIsNone(rules.parse("no front matter"))

    def test_sentences_split_paragraphs_and_bullets(self):
        _, body = rules.parse(RULE_FILE)
        units = rules.sentences(body)
        self.assertEqual(len(units), 2)
        self.assertTrue(units[1].startswith("- A bullet"))


class DeriveQueriesTest(unittest.TestCase):
    RULES = [fake_rule("style", "test-first", "Test first", "2"),
             fake_rule("style", "no-timers", "No timers", "1.11"),
             fake_rule("style", "other", "Other", "2"),
             fake_rule("google", "cpp-friends", "Friends", "cpp#Friends")]

    def test_named_rule(self):
        kind, ids = derive_queries.resolve_rules("style 2 test-first",
                                                 self.RULES)
        self.assertEqual((kind, ids), ("named", ["style/test-first"]))

    def test_title_with_spaces_names_the_rule(self):
        self.assertEqual(
            derive_queries.resolve_rules("AGENTS.md No timers",
                                         self.RULES)[1], ["style/no-timers"])

    def test_section_only(self):
        kind, ids = derive_queries.resolve_rules("docs/style.md 2",
                                                 self.RULES)
        self.assertEqual(kind, "section")
        self.assertEqual(ids, ["style/other", "style/test-first"])

    def test_unresolved(self):
        self.assertEqual(derive_queries.resolve_rules("silent", self.RULES),
                         ("none", []))
        self.assertEqual(
            derive_queries.resolve_rules("process.md step 5", self.RULES),
            ("none", []))


class CommonTest(unittest.TestCase):
    def test_write_or_remove(self):
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "x.txt")
            common.write_or_remove(path, "a")
            self.assertEqual(common.read_text(path), "a\n")
            common.write_or_remove(path, "  \n")
            self.assertFalse(os.path.exists(path))

    def test_read_tsv_skips_comments(self):
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "x.tsv")
            with open(path, "w", encoding="utf-8") as f:
                f.write("h1\th2\n# note\n\na\tb\n")
            self.assertEqual(common.read_tsv(path), [["h1", "h2"], ["a", "b"]])

    def test_md_table_and_para(self):
        self.assertEqual(common.md_table(["a", "b"], [[1, 2]]),
                         "| a | b |\n|---|---|\n| 1 | 2 |")
        self.assertLessEqual(max(len(l) for l in
                                 common.para("word " * 50).split("\n")), 80)


if __name__ == "__main__":
    unittest.main()
