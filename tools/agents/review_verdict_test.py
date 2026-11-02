# SPDX-License-Identifier: MIT
"""Tests for review_verdict: the records of review verdicts by tree, what
land makes of them, and the Reviewed-By trailers built from them."""

import io
import json
import os
import tempfile
import unittest

from lane_fixture import commit, git, write
import review_verdict


class Repo(unittest.TestCase):
    """A git repository with two commits and a dashboard directory."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.repo = os.path.join(tmp.name, "repo")
        self.dashboard = os.path.join(tmp.name, "dashboard")
        os.makedirs(self.repo)
        git(self.repo, "init", "-q", "-b", "main")
        self.first = commit(self.repo, "1.1: first", text="1\n")
        self.second = commit(self.repo, "1.2: second", text="2\n")
        self.tree = git(self.repo, "rev-parse", self.second + "^{tree}")

    def record(self, *extra, commit_id=None, model="claude-opus-5-5",
               role="dcfs-reviewer", verdict="MERGE", round_number="1"):
        out, err = io.StringIO(), io.StringIO()
        code = review_verdict.main(
            ["record", "--repo", self.repo,
             "--commit", commit_id or self.second, "--model", model,
             "--role", role, "--verdict", verdict, "--round", round_number,
             *extra],
            environ={"DCFS_DASHBOARD_DIR": self.dashboard},
            stdout=out, stderr=err, now=lambda: "2026-11-02T12:00:00Z")
        return code, out.getvalue(), err.getvalue()

    def judge(self, tree=None):
        return review_verdict.judge(self.dashboard, tree or self.tree)


class RecordTest(Repo):

    def test_record_writes_the_entry_keyed_by_the_commits_tree(self):
        code, out, err = self.record()

        self.assertEqual((code, err), (0, ""))
        path = os.path.join(self.dashboard, "review", self.tree,
                            "dcfs-reviewer-1.json")
        self.assertIn(path, out)
        with open(path, encoding="utf-8") as f:
            self.assertEqual(json.load(f), {
                "tree": self.tree, "commit": self.second,
                "reviewed": self.second, "model": "claude-opus-5-5",
                "role": "dcfs-reviewer", "verdict": "MERGE", "round": 1,
                "date": "2026-11-02T12:00:00Z"})

    def test_a_short_commit_id_is_resolved_to_the_full_one(self):
        code, _, err = self.record(commit_id=self.second[:12])

        self.assertEqual((code, err), (0, ""))
        self.assertEqual(self.judge(), (None, [
            "Reviewed-By: claude-opus-5-5 (dcfs-reviewer, MERGE)"]))

    def test_a_symbolic_name_is_refused(self):
        # HEAD may have moved since the reviewer read the branch.
        code, _, err = self.record(commit_id="HEAD")

        self.assertEqual(code, 1)
        self.assertIn("name the commit the reviewer read by its id", err)
        self.assertFalse(os.path.exists(self.dashboard))

    def test_an_unknown_commit_is_refused(self):
        code, _, err = self.record(commit_id="0123456789abcdef")

        self.assertEqual(code, 1)
        self.assertIn("is no commit of", err)
        self.assertFalse(os.path.exists(self.dashboard))

    def test_a_round_that_is_no_positive_number_is_refused(self):
        for value in ("0", "-1", "one"):
            code, _, err = self.record(round_number=value)
            self.assertEqual(code, 1, value)
            self.assertIn("--round", err)
        self.assertFalse(os.path.exists(self.dashboard))

    def test_a_model_or_role_that_would_break_the_trailer_is_refused(self):
        for model, role in (("claude (opus)", "dcfs-reviewer"),
                            ("claude-opus-5-5", "Style, Reviewer"),
                            ("claude-opus-5-5", "")):
            code, _, err = self.record(model=model, role=role)
            self.assertEqual(code, 1, (model, role))
        self.assertFalse(os.path.exists(self.dashboard))

    def test_a_trailer_over_72_columns_is_refused(self):
        code, _, err = self.record(model="m" * 50,
                                   role="dcfs-style-reviewer")

        self.assertEqual(code, 1)
        self.assertIn("72 columns", err)

    def test_an_unknown_verdict_is_refused(self):
        with self.assertRaises(SystemExit):
            self.record(verdict="APPROVE")

    def test_nits_fixed_names_the_reviewed_ancestor(self):
        code, _, err = self.record("--reviewed", self.first,
                                   verdict="NITS-FIXED")

        self.assertEqual((code, err), (0, ""))
        path = os.path.join(self.dashboard, "review", self.tree,
                            "dcfs-reviewer-1.json")
        with open(path, encoding="utf-8") as f:
            self.assertEqual(json.load(f)["reviewed"], self.first)

    def test_nits_fixed_without_the_reviewed_commit_is_refused(self):
        code, _, err = self.record(verdict="NITS-FIXED")

        self.assertEqual(code, 1)
        self.assertIn("--reviewed", err)

    def test_nits_fixed_on_a_commit_that_is_no_descendant_is_refused(self):
        # The reviewed commit must come before the one with the nits fixed.
        code, _, err = self.record("--reviewed", self.second,
                                   commit_id=self.first, verdict="NITS-FIXED")

        self.assertEqual(code, 1)
        self.assertIn("is not an ancestor of", err)

    def test_reviewed_with_another_verdict_is_refused(self):
        code, _, err = self.record("--reviewed", self.first)

        self.assertEqual(code, 1)
        self.assertIn("--reviewed is for NITS-FIXED", err)


class JudgeTest(Repo):

    def test_no_record_is_no_verdict(self):
        problem, trailers = self.judge()

        self.assertIn("no review verdict is recorded for tree", problem)
        self.assertIn("docs/rules/process/step-review.md", problem)
        self.assertEqual(trailers, [])

    def test_a_record_of_another_tree_does_not_count(self):
        self.record(commit_id=self.first)

        problem, _ = self.judge()

        self.assertIn("no review verdict is recorded for tree", problem)

    def test_fix_and_block_refuse(self):
        for verdict in ("FIX", "BLOCK"):
            self.record(verdict=verdict)
            problem, trailers = self.judge()
            self.assertIn("is %s" % verdict, problem)
            self.assertEqual(trailers, [])

    def test_a_later_round_decides_and_the_first_is_a_trailer_too(self):
        self.record(verdict="FIX", round_number="1")
        self.record(verdict="FIX", round_number="2")
        self.record(verdict="MERGE", round_number="3")

        self.assertEqual(self.judge(), (None, [
            "Reviewed-By: claude-opus-5-5 (dcfs-reviewer, FIX)",
            "Reviewed-By: claude-opus-5-5 (dcfs-reviewer, MERGE)"]))

    def test_every_role_must_pass(self):
        self.record(role="dcfs-style-reviewer", verdict="MERGE")
        self.record(role="dcfs-reviewer", verdict="BLOCK")

        problem, _ = self.judge()

        self.assertIn("dcfs-reviewer", problem)
        self.assertIn("is BLOCK", problem)

    def test_two_roles_give_a_trailer_each_by_round_then_role(self):
        self.record(role="dcfs-style-reviewer", model="claude-sonnet-5-5")
        self.record("--reviewed", self.first, role="dcfs-reviewer",
                    verdict="NITS-FIXED")

        self.assertEqual(self.judge(), (None, [
            "Reviewed-By: claude-opus-5-5 (dcfs-reviewer, NITS-FIXED)",
            "Reviewed-By: claude-sonnet-5-5 (dcfs-style-reviewer, MERGE)"]))

    def test_an_unreadable_record_is_no_answer(self):
        self.record()
        path = os.path.join(self.dashboard, "review", self.tree,
                            "dcfs-reviewer-1.json")
        for text in ("not json", "[]", json.dumps({"tree": self.tree})):
            write(path, text)
            problem, trailers = self.judge()
            self.assertIn("cannot be read", problem, text)
            self.assertIn("docs/rules/process/fail-no-answer.md", problem)
            self.assertEqual(trailers, [])

    def test_a_record_whose_fields_disagree_with_its_place_is_no_answer(self):
        self.record()
        path = os.path.join(self.dashboard, "review", self.tree,
                            "dcfs-reviewer-1.json")
        with open(path, encoding="utf-8") as f:
            entry = json.load(f)
        for field, value in (("tree", "0" * 40), ("round", 2),
                             ("role", "other"), ("verdict", "APPROVE"),
                             ("round", True)):
            write(path, json.dumps(dict(entry, **{field: value})))
            problem, _ = self.judge()
            self.assertIn("cannot be read", problem, field)

    def test_backed_trailers_of_an_unreadable_record_is_no_answer(self):
        # Not "backs none": that would blame a typed trailer for what is a
        # broken record (docs/rules/process/fail-no-answer.md).
        self.record()
        write(os.path.join(self.dashboard, "review", self.tree,
                           "dcfs-reviewer-1.json"), "not json")

        with self.assertRaisesRegex(review_verdict.RecordError,
                                    "cannot be read"):
            review_verdict.backed_trailers(self.dashboard, self.tree)


class TrailersTest(Repo):

    def test_trailers_join_the_trailer_block_and_replace_old_ones(self):
        # The body ends with the model's Co-Authored-By trailer
        # (docs/rules/style/commit-body.md), so the new ones go before it.
        message = ("1.2: second\n\nWhy it changed.\n\n"
                   "Reviewed-By: typed-by-hand (dcfs-reviewer, MERGE)\n"
                   "Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>\n")

        new = review_verdict.with_trailers(
            self.repo, message,
            ["Reviewed-By: claude-opus-5-5 (dcfs-reviewer, FIX)",
             "Reviewed-By: claude-opus-5-5 (dcfs-reviewer, MERGE)",
             "Reviewed-By: claude-opus-5-5 (dcfs-reviewer, MERGE)"])

        self.assertEqual(new, (
            "1.2: second\n\nWhy it changed.\n\n"
            "Reviewed-By: claude-opus-5-5 (dcfs-reviewer, FIX)\n"
            "Reviewed-By: claude-opus-5-5 (dcfs-reviewer, MERGE)\n"
            "Reviewed-By: claude-opus-5-5 (dcfs-reviewer, MERGE)\n"
            "Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>\n"))

    def test_a_message_without_trailers_gets_a_block(self):
        new = review_verdict.with_trailers(
            self.repo, "1.2: second\n",
            ["Reviewed-By: a (r, MERGE)", "Reviewed-By: a (r, MERGE)"])

        self.assertEqual(new, "1.2: second\n\nReviewed-By: a (r, MERGE)\n"
                         "Reviewed-By: a (r, MERGE)\n")

    def test_the_trailers_are_idempotent(self):
        once = review_verdict.with_trailers(
            self.repo, "1.2: second\n", ["Reviewed-By: a (r, MERGE)"])

        self.assertEqual(review_verdict.with_trailers(
            self.repo, once, ["Reviewed-By: a (r, MERGE)"]), once)

    def test_reviewed_by_values_of_a_message(self):
        self.assertEqual(review_verdict.reviewed_by(
            "s\n\nbody\n\nReviewed-By: a (r, FIX)\nreviewed-by: b (r, MERGE)\n"
            "Co-Authored-By: x\n"),
            ["Reviewed-By: a (r, FIX)", "Reviewed-By: b (r, MERGE)"])


class ShowTest(Repo):

    def show(self, rev):
        out, err = io.StringIO(), io.StringIO()
        code = review_verdict.main(
            ["show", "--repo", self.repo, "--commit", rev],
            environ={"DCFS_DASHBOARD_DIR": self.dashboard},
            stdout=out, stderr=err)
        return code, out.getvalue(), err.getvalue()

    def test_show_prints_the_trailers_land_would_write(self):
        self.record()

        code, out, _ = self.show("HEAD")

        self.assertEqual(code, 0)
        self.assertIn(
            "Reviewed-By: claude-opus-5-5 (dcfs-reviewer, MERGE)\n", out)

    def test_show_without_a_verdict_says_why_and_exits_1(self):
        code, _, err = self.show("HEAD")

        self.assertEqual(code, 1)
        self.assertIn("no review verdict is recorded", err)


if __name__ == "__main__":
    unittest.main()
