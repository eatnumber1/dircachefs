# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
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


class FindingsRowsTest(unittest.TestCase):
    """derive_queries numbers a review row by its place, not its position
    among the files (F854): a new review file renumbers no other row."""

    ROW = "2026-11-14\t%s\t1\t%s\tnit\tc\t-\tf\ts\tno\t\n"

    def write_review(self, root, step, name, reviewer, rows=1):
        path = os.path.join(root, "docs", "plan", "review-findings", step,
                            name)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w", encoding="utf-8", newline="") as f:
            f.write((self.ROW % (step, reviewer)) * rows)

    def test_adding_a_review_file_changes_no_existing_id(self):
        with tempfile.TemporaryDirectory() as root:
            self.write_review(root, "F2", "rev-1.tsv", "rev", rows=2)
            self.write_review(root, "F9", "rev-1.tsv", "rev")
            before = dict(derive_queries.findings_rows(root))
            self.write_review(root, "F1", "rev-1.tsv", "rev", rows=3)
            self.write_review(root, "F2", "aaa-1.tsv", "aaa")
            after = dict(derive_queries.findings_rows(root))
        self.assertEqual(len(before), 3)
        self.assertEqual(len(after), 7)
        for rid, cells in before.items():
            self.assertEqual(after[rid], cells)

    def test_an_id_names_the_review_file_and_the_row(self):
        with tempfile.TemporaryDirectory() as root:
            self.write_review(root, "F2", "rev-1.tsv", "rev", rows=2)
            ids = [rid for rid, _ in derive_queries.findings_rows(root)]
        self.assertEqual(ids, ["F2/rev-1:1", "F2/rev-1:2"])

    def test_a_blank_line_in_a_review_file_is_refused(self):
        with tempfile.TemporaryDirectory() as root:
            self.write_review(root, "F2", "rev-1.tsv", "rev")
            path = os.path.join(root, "docs", "plan", "review-findings",
                                "F2", "rev-1.tsv")
            with open(path, "a", encoding="utf-8", newline="") as f:
                f.write("\n" + self.ROW % ("F2", "rev"))
            with self.assertRaisesRegex(ValueError, "F2/rev-1.tsv row 2"):
                derive_queries.findings_rows(root)

    def test_a_row_in_the_wrong_file_is_refused(self):
        with tempfile.TemporaryDirectory() as root:
            self.write_review(root, "F2", "other-1.tsv", "rev")
            with self.assertRaisesRegex(ValueError,
                                        "belongs in F2/rev-1.tsv"):
                derive_queries.findings_rows(root)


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
