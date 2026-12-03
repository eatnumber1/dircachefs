# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests that dashboard reads the real plan files as they are written.

dashboard_test.py checks the parsers on fixtures; this checks the files they
exist for, so a change to the README's shape or to docs/plan/questions.tsv
that the parsers cannot read fails here, not in russ's terminal. It reads the
workspace like tools/repo_shape_test.py does: the anchor= argument names a
file at the workspace root, `external` keeps Bazel from caching the verdict.
"""

import os
import sys
import tempfile
import unittest

import dashboard
import dashboard_base as base
import dashboard_lanes
import review_findings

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


class RealFollowupsQuestionsTest(unittest.TestCase):

    def test_every_russ_asks_row_is_a_question_the_collector_reads(self):
        rows, problems = dashboard.followups.parse_files(
            dashboard.followups.read_dir(
                os.path.join(REAL["root"], "docs", "plan", "followups")))
        self.assertEqual(problems, [])
        found = dashboard.questions_from_followups(rows)
        marked = [r for r in rows if r["what"].startswith("russ asks")]
        self.assertEqual(len(found), len(marked))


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
        got = base.parse_queue(read_plan_file("README.md"))
        ids = [i["id"] for i in got["items"]]
        self.assertGreater(len(ids), 20)
        self.assertEqual(len(ids), len(set(ids)))

    def test_plan_headings_find_this_steps_entry(self):
        headings = dashboard.plan_headings(
            os.path.join(REAL["root"], "docs", "plan", "phases"))
        self.assertIn("Mission Control",
                      dashboard.heading_for("25.94a", headings))


class RealFindingsAndLedgerTest(unittest.TestCase):

    def test_findings_parse_and_some_are_open(self):
        rows = base.parse_findings(review_findings.ledger_text(REAL["root"]))
        self.assertGreater(len(rows), 100)
        opened = [r for r in rows if base.outcome_kind(r["outcome"])
                  == "open"]
        self.assertGreater(len(opened), 0)

    def test_every_recorded_reviewer_has_a_model_or_the_unrecorded_label(self):
        rows = base.parse_findings(review_findings.ledger_text(REAL["root"]))
        for row in rows:
            self.assertTrue(dashboard.reviewer_model(row["reviewer"]))

    def test_the_ledger_fixture_parses_with_the_columns_the_collectors_read(
            self):
        # The ledger is local state in the dashboard directory, not in the
        # tree; the fixture is a copy of two real rows.
        path = os.path.join(REAL["root"], "tools", "agents", "testdata",
                            "dispatch_ledger_excerpt.tsv")
        with open(path, encoding="utf-8") as f:
            text = f.read()
        self.assertEqual(text.split("\n", 1)[0] + "\n",
                         dashboard_lanes.LEDGER_HEADER)
        rows = base.parse_ledger(text)
        self.assertEqual([r["id"] for r in rows], ["4ca65706", "824bc413"])
        self.assertEqual(rows[0]["step"], "26.46-style")
        self.assertEqual(rows[0]["model"], "claude-sonnet-5-5")
        self.assertEqual(rows[1]["tokens"], "2299021")
        for column in ("id", "dispatched", "step", "agent", "model", "rounds",
                       "verdict", "notes", "tokens"):
            self.assertIn(column, rows[0])

    def test_the_ledger_is_not_a_file_of_the_tree(self):
        path = os.path.join(REAL["root"], "docs", "plan",
                            "dispatch-ledger.tsv")
        self.assertFalse(os.path.exists(path), path)


class RealChoreMechanismsTest(unittest.TestCase):
    """The Stop hook's nudge, run against the real tree."""

    def nudges(self, task_class):
        with tempfile.TemporaryDirectory() as dash:
            env = dashboard_lanes.Env(
                dashboard_dir=dash, lanes_root="", agents_dir="",
                proc_root="", main_repo=REAL["root"],
                now="2026-10-23T09:00:00Z")
            row = {col: "" for col in dashboard_lanes.LEDGER_COLUMNS}
            row.update({"dispatched": "2026-10-23T08:00:00Z",
                        "task_class": task_class})
            ledger = os.path.join(dash, "ledger.tsv")
            dashboard_lanes.write_ledger(ledger, [row, row])
            env.ledger_path = lambda: ledger
            return dashboard_lanes.mechanize_nudges(env)

    def test_a_mechanism_is_a_skill_or_a_script_of_the_tools(self):
        for task_class, path in dashboard_lanes.CHORE_MECHANISMS.items():
            with self.subTest(task_class=task_class):
                self.assertRegex(
                    path, r"^(\.claude/skills/[a-z-]+/SKILL\.md|"
                          r"tools/agents/[a-z_]+\.py)$")

    def test_a_chore_nudges_exactly_while_its_mechanism_is_missing(self):
        for task_class, path in dashboard_lanes.CHORE_MECHANISMS.items():
            with self.subTest(task_class=task_class):
                missing = not os.path.exists(os.path.join(REAL["root"], path))
                self.assertEqual(
                    ["second manual %s today: mechanize it" % task_class]
                    if missing else [], self.nudges(task_class))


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
