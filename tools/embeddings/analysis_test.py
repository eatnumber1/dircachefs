# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests for the helpers of common and rules (step 25.27).

The tests of use a and use c are in the model half, which is not on main
(see tools/embeddings/README.md)."""

import os
import tempfile
import unittest

import common
import rules

RULE_FILE = """---
id: rule-demo
title: Demo rule
section: 1.9
---

**Demo.** Use `std::move` and `Foo()` here.

- A bullet that is long enough to count.
"""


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
