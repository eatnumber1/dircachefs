# SPDX-License-Identifier: MIT
"""Tests that dashboard reads the real plan files as they are written.

dashboard_test.py checks the parsers on fixtures; this checks the files they
exist for, so a change to the README's shape or to docs/plan/questions.tsv
that the parsers cannot read fails here, not in russ's terminal. It reads the
workspace like tools/repo_shape_test.py does: the anchor= argument names a
file at the workspace root, `external` keeps Bazel from caching the verdict.
"""

import os
import sys
import unittest

import dashboard

REAL = {}


def read_plan_file(*parts):
    path = os.path.join(REAL["root"], "docs", "plan", *parts)
    with open(path, encoding="utf-8") as f:
        return f.read()


class RealQuestionsTest(unittest.TestCase):

    def test_questions_tsv_parses(self):
        rows = dashboard.parse_questions(read_plan_file("questions.tsv"))
        ids = [r["id"] for r in rows]
        self.assertEqual(len(ids), len(set(ids)))

    def test_questions_tsv_starts_with_the_header(self):
        first = read_plan_file("questions.tsv").split("\n", 1)[0]
        self.assertEqual(first.split("\t"), dashboard.QUESTION_COLUMNS)


class RealReadmeTest(unittest.TestCase):

    def test_every_milestone_has_entries_and_a_gate(self):
        got = dashboard.parse_milestones(read_plan_file("README.md"))
        ids = [r["id"] for r in got["rows"]]
        self.assertEqual(ids[0], "M0")
        self.assertIn("M5", ids)
        for row in got["rows"]:
            with self.subTest(milestone=row["id"]):
                self.assertGreater(row["total"], 0)
                self.assertTrue(row["gate"])
                self.assertLessEqual(row["done"], row["total"])

    def test_the_queue_has_items_with_unique_ids(self):
        got = dashboard.parse_queue(read_plan_file("README.md"))
        ids = [i["id"] for i in got["items"]]
        self.assertGreater(len(ids), 20)
        self.assertEqual(len(ids), len(set(ids)))

    def test_plan_headings_find_this_steps_entry(self):
        headings = dashboard.plan_headings(
            os.path.join(REAL["root"], "docs", "plan", "phases"))
        self.assertIn("Mission Control",
                      dashboard.heading_for("25.94a", headings))


def main():
    rest = []
    for arg in sys.argv[1:]:
        if arg.startswith("anchor="):
            REAL["root"] = os.path.dirname(
                os.path.realpath(arg[len("anchor="):]))
        else:
            rest.append(arg)
    unittest.main(argv=[sys.argv[0]] + rest)


if __name__ == "__main__":
    main()
