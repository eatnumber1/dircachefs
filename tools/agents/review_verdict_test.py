# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests for review_verdict: the records of review verdicts by tree, what
land makes of them, and the Reviewed-By trailers built from them."""

import io
import json
import math
import os
import random
import shlex
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

from lane_fixture import GIT_IDENTITY, commit, git, write
import model_chain
import review_verdict
import slice_score

OPUS = "claude-opus-5-5"
SONNET = "claude-sonnet-5-5"
DEEPSEEK = "deepseek-v4-pro"
REVIEWER = "dcfs-reviewer"
STYLE = "dcfs-style-reviewer"


class Repo(unittest.TestCase):
    """A git repository whose main has one commit and whose step branch, checked
    out, adds two; and a dashboard directory."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.repo = os.path.join(tmp.name, "repo")
        self.dashboard = os.path.join(tmp.name, "dashboard")
        os.makedirs(self.repo)
        git(self.repo, "init", "-q", "-b", "main")
        self.base = commit(self.repo, "1.1: base", name="base", text="b\n")
        git(self.repo, "checkout", "-q", "-b", "step")
        self.first = commit(self.repo, "1.2: first", text="1\n")
        self.second = commit(self.repo, "1.2: second", text="2\n")
        self.tree = self.tree_of(self.second)
        self.now = "2026-11-02T12:00:00Z"

    def tree_of(self, rev):
        return git(self.repo, "rev-parse", rev + "^{tree}")

    def run_main(self, argv):
        out, err = io.StringIO(), io.StringIO()
        code = review_verdict.main(
            argv, environ={"DCFS_DASHBOARD_DIR": self.dashboard},
            stdout=out, stderr=err, now=lambda: self.now)
        return code, out.getvalue(), err.getvalue()

    def record(self, *extra, commit_id=None, model=OPUS, role=REVIEWER,
               verdict="MERGE", round_number="1"):
        return self.run_main(
            ["record", "--repo", self.repo,
             "--commit", commit_id or self.second, "--model", model,
             "--role", role, "--verdict", verdict, "--round", round_number,
             "--main", "main", *extra])

    def recorded(self, *extra, **kwargs):
        code, _, err = self.record(*extra, **kwargs)
        self.assertEqual((code, err), (0, ""))

    def style(self, commit_id=None, verdict="MERGE", round_number="1"):
        """The style review every step has (step-review.md)."""
        self.recorded(commit_id=commit_id, model=SONNET, role=STYLE,
                      verdict=verdict, round_number=round_number)

    def judge(self, commit_id=None):
        return review_verdict.judge(self.repo, self.dashboard,
                                    commit_id or self.second, "main")

    def entry_path(self, tree=None, role=REVIEWER, round_number=1):
        return os.path.join(self.dashboard, "review", tree or self.tree,
                            "%s-%d.json" % (role, round_number))

    def read_entry(self, tree=None, role=REVIEWER, round_number=1):
        with open(self.entry_path(tree, role, round_number),
                  encoding="utf-8") as f:
            return json.load(f)


class RecordTest(Repo):

    def test_record_writes_the_entry_keyed_by_the_commits_tree(self):
        code, out, err = self.record()

        self.assertEqual((code, err), (0, ""))
        self.assertIn(self.entry_path(), out)
        self.assertEqual(self.read_entry(), {
            "tree": self.tree, "commit": self.second,
            "reviewed": self.second, "rebased_from": None, "model": OPUS,
            "role": REVIEWER, "verdict": "MERGE", "round": 1,
            "date": "2026-11-02T12:00:00Z",
            "delta_id": review_verdict.delta_id(
                self.repo, "main", self.second)[0],
            "base": git(self.repo, "rev-parse", "main")})

    def test_the_route_is_recorded_when_given_and_absent_when_not(self):
        self.recorded("--route", "api")
        self.assertEqual(self.read_entry()["route"], "api")

    def test_a_record_without_a_route_has_none(self):
        self.recorded()
        self.assertNotIn("route", self.read_entry())

    def test_a_record_with_a_malformed_route_is_no_answer(self):
        self.recorded("--route", "api")
        self.style()
        path = self.entry_path()
        entry = self.read_entry()
        entry["route"] = "a b"
        with open(path, "w", encoding="utf-8") as f:
            json.dump(entry, f)
        self.assertIn("route", self.judge()[0])

    def test_a_route_that_would_break_the_trailer_is_refused(self):
        code, _, err = self.record("--route", "a b")
        self.assertEqual(code, 1)
        self.assertIn("--route", err)

    def test_a_short_commit_id_is_resolved_to_the_full_one(self):
        self.recorded(commit_id=self.second[:12])
        self.style()

        self.assertEqual(self.judge(), (None, [
            "Reviewed-By: claude-opus-5-5 (dcfs-reviewer, MERGE)",
            "Reviewed-By: claude-sonnet-5-5 (dcfs-style-reviewer, MERGE)"]))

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

    def test_a_model_that_would_break_the_trailer_is_refused(self):
        code, _, err = self.record(model="claude (opus)")

        self.assertEqual(code, 1)
        self.assertIn("--model", err)
        self.assertFalse(os.path.exists(self.dashboard))

    def test_a_role_that_is_no_reviewer_role_is_refused(self):
        for role in ("Style, Reviewer", "", "my-reviewer", "dcfs-implementer"):
            code, _, err = self.record(role=role)
            self.assertEqual(code, 1, role)
            self.assertIn("dcfs-reviewer, dcfs-style-reviewer, "
                          "dcfs-fact-checker", err)
        self.assertFalse(os.path.exists(self.dashboard))

    def test_the_fact_checker_is_a_reviewer_role(self):
        self.recorded(role="dcfs-fact-checker")

    def test_a_trailer_over_72_columns_is_refused(self):
        code, _, err = self.record(model="m" * 50, role=STYLE)

        self.assertEqual(code, 1)
        self.assertIn("72 columns", err)

    def test_an_unknown_verdict_is_refused(self):
        with self.assertRaises(SystemExit):
            self.record(verdict="APPROVE")

    def test_nits_fixed_names_the_reviewed_ancestor(self):
        self.recorded("--reviewed", self.first, verdict="NITS-FIXED")

        self.assertEqual(self.read_entry()["reviewed"], self.first)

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

    def test_another_verdict_for_a_recorded_round_is_refused(self):
        # A later verdict is a new round, never a rewrite of an earlier one.
        self.recorded(verdict="FIX")

        code, _, err = self.record(verdict="MERGE")

        self.assertEqual(code, 1)
        self.assertIn("is recorded as FIX", err)
        self.assertIn("--round 2", err)
        self.assertEqual(self.read_entry()["verdict"], "FIX")

    def test_a_round_without_its_options_is_refused(self):
        code, _, err = self.run_main(["record", "--repo", self.repo,
                                      "--commit", self.second])

        self.assertEqual(code, 1)
        self.assertIn("needs --model, --role, --verdict, --round", err)
        self.assertFalse(os.path.exists(self.dashboard))

    def test_a_round_over_a_record_that_cannot_be_read_is_refused(self):
        write(self.entry_path(), "not json")

        code, _, err = self.record()

        self.assertEqual(code, 1)
        self.assertIn("cannot be read", err)
        with open(self.entry_path(), encoding="utf-8") as f:
            self.assertEqual(f.read(), "not json")

    def test_the_same_verdict_for_a_recorded_round_is_recorded_again(self):
        self.recorded(verdict="FIX")

        self.recorded(verdict="FIX")

        self.assertEqual(self.read_entry()["verdict"], "FIX")


class JudgeTest(Repo):

    def test_no_record_is_no_verdict(self):
        problem, trailers = self.judge()

        self.assertIn("no review verdict is recorded for tree", problem)
        self.assertIn("docs/rules/process/step-review.md", problem)
        self.assertEqual(trailers, [])

    def test_a_record_of_another_tree_does_not_count(self):
        self.recorded(commit_id=self.first)

        problem, _ = self.judge()

        self.assertIn("no review verdict is recorded for tree", problem)

    def test_fix_and_block_refuse(self):
        self.style()
        for number, verdict in enumerate(("FIX", "BLOCK"), 1):
            self.recorded(verdict=verdict, round_number=str(number))
            problem, trailers = self.judge()
            self.assertIn("is %s" % verdict, problem)
            self.assertEqual(trailers, [])

    def test_without_a_style_review_the_tree_may_not_merge(self):
        # step-review.md: every step's diff is reviewed by
        # dcfs-style-reviewer before it merges.
        self.recorded()

        problem, trailers = self.judge()

        self.assertIn("no dcfs-style-reviewer verdict", problem)
        self.assertIn("docs/rules/process/step-review.md", problem)
        self.assertEqual(trailers, [])

    def test_a_later_round_decides_and_the_first_is_a_trailer_too(self):
        self.style()
        self.recorded(verdict="FIX", round_number="1")
        self.recorded(verdict="FIX", round_number="2")
        self.recorded(verdict="MERGE", round_number="3")

        self.assertEqual(self.judge(), (None, [
            "Reviewed-By: claude-opus-5-5 (dcfs-reviewer, FIX)",
            "Reviewed-By: claude-sonnet-5-5 (dcfs-style-reviewer, MERGE)",
            "Reviewed-By: claude-opus-5-5 (dcfs-reviewer, MERGE)"]))

    def test_every_role_must_pass(self):
        self.style()
        self.recorded(verdict="BLOCK")

        problem, _ = self.judge()

        self.assertIn("dcfs-reviewer", problem)
        self.assertIn("is BLOCK", problem)

    def test_two_roles_give_a_trailer_each_by_round_then_role(self):
        self.style()
        self.recorded(commit_id=self.first)
        self.recorded("--reviewed", self.first, verdict="NITS-FIXED")

        self.assertEqual(self.judge(), (None, [
            "Reviewed-By: claude-opus-5-5 (dcfs-reviewer, NITS-FIXED)",
            "Reviewed-By: claude-sonnet-5-5 (dcfs-style-reviewer, MERGE)"]))

    def test_nits_fixed_after_a_fix_of_the_reviewed_tree_refuses(self):
        # NITS-FIXED is a MERGE whose nits were fixed after it: a FIX of the
        # reviewed commit's tree is no MERGE, and fixing it needs a round.
        self.style()
        self.recorded(commit_id=self.first, verdict="FIX")
        self.recorded("--reviewed", self.first, verdict="NITS-FIXED")

        problem, trailers = self.judge()

        self.assertIn("NITS-FIXED", problem)
        self.assertIn("no MERGE of dcfs-reviewer", problem)
        self.assertEqual(trailers, [])

    def test_nits_fixed_without_a_record_of_the_reviewed_tree_refuses(self):
        self.style()
        self.recorded("--reviewed", self.first, verdict="NITS-FIXED")

        problem, _ = self.judge()

        self.assertIn("no MERGE of dcfs-reviewer", problem)

    def test_nits_fixed_of_a_commit_on_main_refuses(self):
        # main's commit is no review of the step.
        self.style()
        self.recorded(commit_id=self.base)
        self.recorded("--reviewed", self.base, verdict="NITS-FIXED")

        problem, _ = self.judge()

        self.assertIn("is on main", problem)

    def test_nits_fixed_of_a_commit_the_judged_one_does_not_contain(self):
        # Another commit with the same tree, whose history lacks the commit
        # the reviewer read.
        self.style()
        self.recorded(commit_id=self.first)
        self.recorded("--reviewed", self.first, verdict="NITS-FIXED")
        other = git(self.repo, "commit-tree", self.tree, "-p", self.base,
                    "-m", "1.2: same tree")

        problem, _ = self.judge(other)

        self.assertIn("is not an ancestor of", problem)

    def test_an_unreadable_record_is_no_answer(self):
        self.recorded()
        for text in ("not json", "[]", json.dumps({"tree": self.tree})):
            write(self.entry_path(), text)
            problem, trailers = self.judge()
            self.assertIn("cannot be read", problem, text)
            self.assertIn("docs/rules/process/fail-no-answer.md", problem)
            self.assertEqual(trailers, [])

    def test_a_record_path_that_is_no_directory_is_no_answer(self):
        write(os.path.join(self.dashboard, "review", self.tree), "a file\n")

        problem, trailers = self.judge()

        self.assertIn("cannot be read", problem)
        self.assertEqual(trailers, [])

    def assert_no_record(self, entry, why):
        write(self.entry_path(), json.dumps(entry))
        problem, _ = self.judge()
        self.assertIn("cannot be read", problem, why)

    def test_a_record_whose_fields_disagree_with_its_place_is_no_answer(self):
        self.recorded()
        entry = self.read_entry()
        for field, value in (("tree", "0" * 40), ("round", 2),
                             ("role", "other"), ("verdict", "APPROVE"),
                             ("round", True)):
            self.assert_no_record(dict(entry, **{field: value}), field)

    def test_a_record_with_a_malformed_field_is_no_answer(self):
        self.recorded()
        entry = self.read_entry()
        for field, value in (("commit", "HEAD"), ("commit", 5),
                             ("reviewed", "not-an-id"),
                             ("rebased_from", "zz"), ("date", 5),
                             ("date", None), ("model", "m" * 60)):
            self.assert_no_record(dict(entry, **{field: value}),
                                  (field, value))

    def test_a_record_rebased_from_its_own_commit_is_no_answer(self):
        self.recorded()
        self.assert_no_record(dict(self.read_entry(),
                                   rebased_from=self.second), "rebased_from")

    def test_a_commit_the_repo_lacks_may_not_merge(self):
        problem, trailers = self.judge("0" * 40)

        self.assertIn("is no commit of", problem)
        self.assertEqual(trailers, [])

    def test_a_nits_fixed_naming_a_commit_the_repo_lacks_is_no_answer(self):
        self.style()
        self.recorded("--reviewed", self.first, verdict="NITS-FIXED")
        write(self.entry_path(), json.dumps(dict(self.read_entry(),
                                                 reviewed="0" * 40)))

        problem, _ = self.judge()

        self.assertIn("git cannot tell, which is no answer", problem)

    def test_rebased_records_that_come_back_to_their_commit_refuse(self):
        # Records by hand: `record --rebased-from` refuses a commit of the
        # same tree, which is what makes the loop.
        other = git(self.repo, "commit-tree", self.tree, "-p", self.first,
                    "-m", "1.2: same tree")
        for role in (REVIEWER, STYLE):
            write(self.entry_path(role=role), json.dumps({
                "tree": self.tree, "commit": other, "reviewed": other,
                "rebased_from": self.second, "model": OPUS, "role": role,
                "verdict": "MERGE", "round": 1, "date": "2026-11-02"}))

        problem, _ = self.judge()

        self.assertIn("come back to it", problem)

    def test_a_merge_that_names_another_reviewed_commit_is_no_answer(self):
        self.recorded()
        self.assert_no_record(dict(self.read_entry(), reviewed=self.first),
                              "reviewed")

    def test_a_nits_fixed_that_reviewed_its_own_commit_is_no_answer(self):
        self.recorded("--reviewed", self.first, verdict="NITS-FIXED")
        self.assert_no_record(dict(self.read_entry(), reviewed=self.second),
                              "reviewed")

    def test_backed_trailers_of_an_unreadable_record_is_no_answer(self):
        # Not "backs none": that would blame a typed trailer for what is a
        # broken record (docs/rules/process/fail-no-answer.md).
        self.recorded()
        write(self.entry_path(), "not json")

        with self.assertRaisesRegex(review_verdict.RecordError,
                                    "cannot be read"):
            review_verdict.backed_trailers(self.dashboard, self.tree)


class OneBarTest(Repo):
    """docs/rules/process/one-review-bar.md (russ, 2026-11-07: "I want a high
    quality bar everywhere"): one bar for every path. The deciding round of
    a step stands only when Opus, whose seat no screen has measured, or a
    model that holds status `deciding` for every slice in main's
    docs/plan/slice-screen.tsv has passed the tree."""

    TABLE = "docs/plan/slice-screen.tsv"
    SLICES = ("tests", "errors", "facts", "evidence")

    def deciding(self, commit_id=None, model=DEEPSEEK, verdict="MERGE",
                 round_number="1"):
        self.recorded(commit_id=commit_id, model=model, verdict=verdict,
                      round_number=round_number)

    def step_touching(self, name):
        """The step branch's tip, which also changes `name` (each call
        writes different text, so that a repeated name still commits)."""
        self.touches = getattr(self, "touches", 0) + 1
        tip = commit(self.repo, "1.2: touches", name=name,
                     text="s%d\n" % self.touches)
        self.style(commit_id=tip)
        return tip

    # The scorer files main holds, by path: their digest names the scorer.
    SCORER_TEXTS = {"tools/agents/slice_score.py": "# the rule\n",
                    "tools/agents/review_findings.py": "# the grammar\n"}

    def screen(self, rows, scorer=None):
        """Commits `rows` ((model, slice, status)) to main's table, each
        naming `scorer` (by default the digest of the scorer files it also
        commits there), then returns to the step branch."""
        if scorer is None:
            scorer = slice_score.scorer_digest(
                lambda path: self.SCORER_TEXTS[path].encode())
        header = ["model", "slice", "corpus", "hits", "positives",
                  "recall_lo", "alarms", "cleans", "alarm_hi", "alarm_bar",
                  "status", "measured", "evidence", "scorer"]
        lines = ["\t".join(header)] + [
            "\t".join([model, name, "c", "9", "9", "0.9", "0", "9", "0.1",
                        "0", status, "2026-11-07", "e", scorer])
            for model, name, status in rows]
        git(self.repo, "checkout", "-q", "main")
        for path, text in self.SCORER_TEXTS.items():
            commit(self.repo, "1.1: scorer", name=path, text=text)
        commit(self.repo, "1.1: screen", name=self.TABLE,
               text="\n".join(lines) + "\n")
        git(self.repo, "checkout", "-q", "step")

    def full_status(self, model, status="deciding"):
        return [(model, name, status) for name in self.SLICES]

    def test_opus_alone_decides_a_step(self):
        self.style()
        self.deciding(model=OPUS)

        problem, trailers = self.judge()

        self.assertIsNone(problem)
        self.assertEqual(len(trailers), 2)

    def test_a_deepseek_merge_alone_decides_no_step(self):
        self.style()
        self.deciding()

        problem, _ = self.judge()

        self.assertIn("one-review-bar", problem)
        self.assertIn(DEEPSEEK, problem)

    def test_no_unmeasured_model_decides_alone_on_any_path(self):
        for model in (DEEPSEEK, SONNET, "kimi-k3", "gpt-6.1-sol",
                      "gemini-3.8-flash-high", "lamport-delta-read"):
            for name in ("docs/note.md", "tools/x.py", "dcfs/a.cc"):
                tip = self.step_touching(name)
                self.deciding(commit_id=tip, model=model)

                problem, _ = self.judge(tip)

                self.assertIn("one-review-bar", problem, (model, name))

    def test_opus_decides_a_protocol_step(self):
        tip = self.step_touching("formal/x.tla")
        self.deciding(commit_id=tip, model=OPUS)

        self.assertIsNone(self.judge(tip)[0])

    def test_a_model_deciding_on_every_slice_decides_alone(self):
        self.screen(self.full_status(DEEPSEEK))
        self.style()
        self.deciding()

        self.assertIsNone(self.judge()[0])

    def test_a_model_deciding_on_every_slice_decides_a_protocol_step(self):
        self.screen(self.full_status(DEEPSEEK))
        tip = self.step_touching("dcfs/backing.cc")
        self.deciding(commit_id=tip)

        self.assertIsNone(self.judge(tip)[0])

    def test_a_table_written_by_another_scorer_is_stale(self):
        # F872: a rule change in slice_score.py makes every row it
        # did not write stale, so a snapshot never outlives its scorer.
        self.screen(self.full_status(DEEPSEEK), scorer="0" * 64)
        self.style()
        self.deciding()

        problem, _ = self.judge()

        self.assertIn("slice-screen.tsv is stale: rerun slice_score --write",
                      problem)

    def test_a_stale_table_is_no_answer_of_whether_the_bar_refuses(self):
        # A table that cannot be trusted says nothing of who may decide:
        # the deciding seat must not go to an ordinary pick on its word.
        self.screen(self.full_status(DEEPSEEK), scorer="0" * 64)
        self.style()
        self.deciding()
        rounds = review_verdict.rounds_by_role(review_verdict.read_entries(
            self.dashboard, self.tree))[REVIEWER]

        with self.assertRaisesRegex(review_verdict.RecordError,
                                    "slice-screen.tsv is stale"):
            review_verdict.bar_refuses(self.repo, self.dashboard, "main",
                                       rounds, self.second)

    def test_a_table_with_no_scorer_column_is_stale(self):
        self.commit_table("model\tslice\tstatus\n" + "".join(
            "%s\t%s\tdeciding\n" % (DEEPSEEK, name) for name in self.SLICES))
        self.style()
        self.deciding()

        problem, _ = self.judge()

        self.assertIn("slice-screen.tsv is stale", problem)

    def test_a_grammar_change_makes_the_table_stale(self):
        self.screen(self.full_status(DEEPSEEK))
        git(self.repo, "checkout", "-q", "main")
        commit(self.repo, "1.1: grammar",
               name="tools/agents/review_findings.py",
               text="# another grammar\n")
        git(self.repo, "checkout", "-q", "step")
        self.style()
        self.deciding()

        self.assertIn("slice-screen.tsv is stale", self.judge()[0])

    def test_one_missing_slice_refuses(self):
        self.screen(self.full_status(DEEPSEEK)[:-1])
        self.style()
        self.deciding()

        problem, _ = self.judge()

        self.assertIn("evidence", problem)

    def test_an_advisory_slice_refuses(self):
        rows = self.full_status(DEEPSEEK)
        rows[1] = (DEEPSEEK, "errors", "advisory")
        self.screen(rows)
        self.style()
        self.deciding()

        problem, _ = self.judge()

        self.assertIn("errors", problem)

    def test_the_status_of_another_model_does_not_count(self):
        self.screen(self.full_status("kimi-k3"))
        self.style()
        self.deciding()

        self.assertIn("one-review-bar", self.judge()[0])

    def test_a_table_that_cannot_be_read_is_no_answer(self):
        git(self.repo, "checkout", "-q", "main")
        commit(self.repo, "1.1: screen", name=self.TABLE, text="not a table\n")
        git(self.repo, "checkout", "-q", "step")
        self.style()
        self.deciding()

        problem, _ = self.judge()

        self.assertIn("slice-screen.tsv", problem)
        self.assertIn(premerge_no_answer(), problem)

    def test_a_second_reviewer_s_opus_merge_lets_a_deepseek_merge_stand(self):
        self.style()
        self.deciding(model=OPUS, round_number="1")
        self.deciding(round_number="2")

        self.assertIsNone(self.judge()[0])

    def test_an_opus_fix_before_a_deepseek_merge_does_not_stand(self):
        self.style()
        self.deciding(model=OPUS, verdict="FIX", round_number="1")
        self.deciding(round_number="2")

        self.assertIn("one-review-bar", self.judge()[0])

    def test_a_deepseek_fix_is_trusted(self):
        self.style()
        self.deciding(verdict="FIX")

        self.assertIn("is FIX", self.judge()[0])

    def test_a_nits_fixed_after_a_deepseek_merge_decides_nothing(self):
        self.style(commit_id=self.first)
        self.deciding(commit_id=self.first)
        self.style()
        self.recorded("--reviewed", self.first, model=DEEPSEEK,
                      verdict="NITS-FIXED")

        self.assertIn("one-review-bar", self.judge()[0])

    def test_a_nits_fixed_after_an_opus_merge_stands(self):
        self.style(commit_id=self.first)
        self.deciding(commit_id=self.first, model=OPUS)
        self.style()
        self.recorded("--reviewed", self.first, model=OPUS,
                      verdict="NITS-FIXED")

        self.assertIsNone(self.judge()[0])

    def test_a_bare_id_gets_no_rows_of_a_prefixed_one(self):
        # The table holds every slice under the prefixed name, so only
        # the exact lookup keeps the bare id from standing: without the
        # table this would be refused for the missing table instead.
        self.style()
        self.screen([("openrouter-deepseek-v4-pro", slice_, "deciding")
                     for slice_ in review_verdict.SLICES])
        self.deciding(model="deepseek-v4-pro")

        self.assertIn("one-review-bar", self.judge()[0])

    def test_a_vendor_prefixed_id_stands_by_its_own_table_rows(self):
        self.style()
        self.screen([("openrouter-deepseek-v4-pro", slice_, "deciding")
                     for slice_ in review_verdict.SLICES])
        self.deciding(model="openrouter-deepseek-v4-pro")

        self.assertIsNone(self.judge()[0])

    def test_a_nits_fixed_naming_an_unknown_commit_is_no_answer(self):
        rounds = [{"verdict": "NITS-FIXED", "reviewed": "f" * 40,
                   "model": OPUS, "round": 1, "role": REVIEWER}]

        with self.assertRaises(review_verdict.RecordError):
            review_verdict.bar_problem(
                self.repo, self.dashboard, "main", REVIEWER, rounds)

    def test_an_opus_fix_is_not_outvoted_by_an_earlier_opus_merge(self):
        self.style()
        self.deciding(model=OPUS, round_number="1")
        self.deciding(model=OPUS, verdict="FIX", round_number="2")
        self.deciding(round_number="3")

        self.assertIn("one-review-bar", self.judge()[0])

    def test_a_deepseek_nits_fixed_after_an_opus_fix_refuses(self):
        self.style(commit_id=self.first)
        self.deciding(commit_id=self.first)
        self.style()
        self.deciding(model=OPUS, verdict="FIX", round_number="1")
        self.recorded("--reviewed", self.first, model=DEEPSEEK,
                      verdict="NITS-FIXED", round_number="2")

        self.assertIn("one-review-bar", self.judge()[0])

    def test_an_opus_nits_fixed_of_a_deepseek_merge_refuses(self):
        # Fixing the nits of a review is not a review: the model that
        # decided is the one that wrote the MERGE.
        self.style(commit_id=self.first)
        self.deciding(commit_id=self.first)
        self.style()
        self.recorded("--reviewed", self.first, model=OPUS,
                      verdict="NITS-FIXED")

        self.assertIn("one-review-bar", self.judge()[0])

    def test_only_a_claude_opus_id_is_opus(self):
        for model in ("qwen3-4b-claude-opus-distill", "lamport-opus-delta-read",
                      "claude-opus-3", "opus", "claude-opus-5-5-x"):
            tip = self.step_touching("tools/%s.py" % model)
            self.deciding(commit_id=tip, model=model)

            self.assertIn("one-review-bar", self.judge(tip)[0], model)

    def test_a_claude_opus_id_with_an_effort_is_opus(self):
        for model in ("claude-opus-5-5-high", "claude-opus-5-5-low",
                      "claude-opus-5-5-xhigh", "max-claude-opus-5-5-xhigh",
                      "claude-opus-5"):
            tip = self.step_touching("tools/%s.py" % model)
            self.deciding(commit_id=tip, model=model)

            self.assertIsNone(self.judge(tip)[0], model)

    def test_a_step_with_no_deciding_reviewer_round_refuses(self):
        self.style()

        problem, _ = self.judge()

        self.assertIn("dcfs-reviewer", problem)
        self.assertIn("one-review-bar", problem)

    def test_a_deepseek_review_recorded_as_a_fact_check_does_not_decide(self):
        self.style()
        self.recorded(model=DEEPSEEK, role="dcfs-fact-checker")

        self.assertIn("one-review-bar", self.judge()[0])

    def commit_table(self, text):
        git(self.repo, "checkout", "-q", "main")
        commit(self.repo, "1.1: screen", name=self.TABLE, text=text)
        git(self.repo, "checkout", "-q", "step")

    GRANTS = "docs/plan/deciding-grants.tsv"
    # The records' form of the chain entry, route included
    # (slice_score.model_name), as the slice table names it.
    CARBON = "agy-gemini-4-carbon-high"
    GRANT_HEADER = "model\tgranted\twords\tends\n"

    def grant(self, rows=None, header=GRANT_HEADER, branch="main"):
        """Commits a grants table holding `rows` (lines with no newline;
        by default one grant to CARBON) on `branch`, then returns to the
        step branch."""
        if rows is None:
            rows = ["%s\t2026-11-14\truss, 2026-11-14: \"Yes agreed.\"\t"
                    "slice-screen" % self.CARBON]
        git(self.repo, "checkout", "-q", branch)
        commit(self.repo, "1.1: grant", name=self.GRANTS,
               text=header + "".join(row + "\n" for row in rows))
        git(self.repo, "checkout", "-q", "step")

    def test_a_granted_model_decides_alone(self):
        # F942 (russ, 2026-11-14: "Yes agreed. Carbon's exception ends
        # when its screen reports."): a recorded grant seats a model the
        # screen has not measured yet.
        self.assertEqual(slice_score.model_name("agy/gemini-4-carbon-high"),
                         self.CARBON)
        self.grant()
        self.style()
        self.deciding(model=self.CARBON)

        self.assertIsNone(self.judge()[0])

    def test_a_grant_stands_while_only_other_models_have_rows(self):
        self.grant()
        self.screen(self.full_status(DEEPSEEK, "advisory"))
        self.style()
        self.deciding(model=self.CARBON)

        self.assertIsNone(self.judge()[0])

    def test_a_grant_that_names_an_unknown_end_is_no_answer(self):
        self.grant(["%s\t2026-11-14\truss, 2026-11-14: w\tnever"
                    % self.CARBON])
        self.style()
        self.deciding(model=self.CARBON)

        problem, _ = self.judge()

        self.assertIn("never", problem)
        self.assertIn(premerge_no_answer(), problem)

    def test_a_grants_table_with_no_ends_column_is_no_answer(self):
        self.grant(["%s\t2026-11-14\twords" % self.CARBON],
                   header="model\tgranted\twords\n")
        self.style()
        self.deciding(model=self.CARBON)

        problem, _ = self.judge()

        self.assertIn(self.GRANTS, problem)
        self.assertIn(premerge_no_answer(), problem)

    def test_a_grant_ends_when_its_model_has_a_screen_row(self):
        self.grant()
        self.screen([(self.CARBON, "tests", "advisory")])
        self.style()
        self.deciding(model=self.CARBON)

        self.assertIn("one-review-bar", self.judge()[0])

    def test_rebased_entries_judge_the_old_tree_on_the_given_tables(self):
        # docs/rules/process/one-review-bar.md: a batch member's tables are the
        # batch base's, never an earlier member's, which has not landed: its
        # edit of the grants table must not seat the reviewer of a later member.
        self.style()
        self.deciding(model=self.CARBON)
        git(self.repo, "branch", "parent", "main")
        self.grant(branch="parent")
        git(self.repo, "rebase", "-q", "parent")
        new = git(self.repo, "rev-parse", "HEAD")

        with self.assertRaisesRegex(review_verdict.RecordError,
                                    "one-review-bar"):
            review_verdict.rebased_entries(
                self.repo, self.dashboard, new, self.second, "parent",
                self.now, tables="main")
        carried = review_verdict.rebased_entries(
            self.repo, self.dashboard, new, self.second, "parent", self.now)
        self.assertEqual(len(carried), 2)

    def test_a_mechanical_carry_judges_its_source_on_the_given_tables(self):
        self.style()
        self.deciding(model=self.CARBON)
        git(self.repo, "branch", "parent", "main")
        self.grant(branch="parent")
        git(self.repo, "rebase", "-q", "parent")
        new = git(self.repo, "rev-parse", "HEAD")

        problem, _ = review_verdict.judge(
            self.repo, self.dashboard, new, "parent", tables="main")

        self.assertIn("one-review-bar", problem)
        self.assertIsNone(review_verdict.judge(
            self.repo, self.dashboard, new, "parent")[0])

    def test_a_grant_to_another_model_does_not_count(self):
        self.grant()
        self.style()
        self.deciding(model="agy-gemini-4-carbon-medium")

        self.assertIn("one-review-bar", self.judge()[0])

    def test_a_grant_on_the_step_branch_does_not_count(self):
        self.grant(branch="step")
        tip = git(self.repo, "rev-parse", "HEAD")
        self.style(commit_id=tip)
        self.deciding(commit_id=tip, model=self.CARBON)

        self.assertIn("one-review-bar", self.judge(tip)[0])

    def test_a_grant_not_in_russs_words_is_no_answer(self):
        # A grant is russ's: its words start with his name and the day,
        # so a row any commit adds without them seats no one.
        self.grant(["%s\t2026-11-14\tMain: \"go\"\tslice-screen"
                    % self.CARBON])
        self.style()
        self.deciding(model=self.CARBON)

        problem, _ = self.judge()

        self.assertIn("russ, YYYY-MM-DD", problem)
        self.assertIn(premerge_no_answer(), problem)

    def test_a_grants_row_of_three_columns_is_no_answer(self):
        self.grant(["%s\t2026-11-14\twords" % self.CARBON])
        self.style()
        self.deciding(model=self.CARBON)

        problem, _ = self.judge()

        self.assertIn("3 columns", problem)
        self.assertIn(premerge_no_answer(), problem)

    def test_a_grants_table_naming_a_model_twice_is_no_answer(self):
        row = "%s\t2026-11-14\truss, 2026-11-14: w\tslice-screen" % self.CARBON
        self.grant([row, row])
        self.style()
        self.deciding(model=self.CARBON)

        problem, _ = self.judge()

        self.assertIn("twice", problem)
        self.assertIn(premerge_no_answer(), problem)

    def test_a_table_with_two_rows_for_a_model_and_slice_is_no_answer(self):
        rows = self.full_status(DEEPSEEK)
        self.screen(rows + [(DEEPSEEK, "tests", "advisory")])
        self.style()
        self.deciding()

        problem, _ = self.judge()

        self.assertIn("twice", problem)
        self.assertIn(premerge_no_answer(), problem)

    def test_a_table_with_only_its_header_decides_nothing(self):
        self.screen([])
        self.style()
        self.deciding()

        self.assertIn("one-review-bar", self.judge()[0])

    def test_a_row_with_no_status_is_no_answer(self):
        self.commit_table("model\tslice\tstatus\n%s\ttests\n" % DEEPSEEK)
        self.style()
        self.deciding()

        self.assertIn("no status", self.judge()[0])

    def test_a_table_that_is_not_utf8_is_no_answer(self):
        path = os.path.join(self.repo, self.TABLE)
        git(self.repo, "checkout", "-q", "main")
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "wb") as f:
            f.write(b"model\tslice\tstatus\n\xff\xfe\n")
        git(self.repo, "add", self.TABLE)
        git(self.repo, "commit", "-q", "-m", "1.1: screen")
        git(self.repo, "checkout", "-q", "step")
        self.style()
        self.deciding()

        problem, _ = self.judge()

        self.assertIn("slice-screen.tsv", problem)

    def test_git_failing_to_read_main_refuses_a_model_that_needs_the_table(
            self):
        self.style()
        self.deciding()

        problem, _ = review_verdict.judge(self.repo, self.dashboard,
                                          self.second, "no-such-main")

        self.assertIn("slice-screen.tsv", problem)
        self.assertIn(premerge_no_answer(), problem)

    def test_an_empty_slice_set_decides_nothing(self):
        self.screen(self.full_status(DEEPSEEK))
        self.style()
        self.deciding()

        with mock.patch.object(review_verdict, "SLICES", ()):
            self.assertIn("one-review-bar", self.judge()[0])

    def test_a_route_prefixed_opus_id_is_opus(self):
        # The chain entries max/claude-opus-5-5#high and
        # agy/claude-opus-5-5-high, as the table's model form writes them.
        for model in ("max-claude-opus-5-5-high", "agy-claude-opus-5-5-high",
                      "claude-opus-10"):
            tip = self.step_touching("tools/%s.py" % model)
            self.deciding(commit_id=tip, model=model)

            self.assertIsNone(self.judge(tip)[0], model)

    def test_opus_by_the_api_route_is_opus(self):
        # api/claude-opus-5-5 is the same model as max/ and agy/ by
        # another billing route, and a deciding entry of dcfs-reviewer's
        # chain: as `send` records a seat that ran on it (run_model).
        for model in (review_verdict.run_model("api/claude-opus-5-5"),
                      "api-claude-opus-5-5-medium"):
            tip = self.step_touching("tools/%s.py" % model)
            self.deciding(commit_id=tip, model=model)

            self.assertIsNone(self.judge(tip)[0], model)

    def test_a_trailing_newline_does_not_make_an_opus_id(self):
        self.assertFalse(review_verdict.is_opus("claude-opus-5-5\n"))

    def test_a_vendor_prefix_does_not_make_an_opus_id(self):
        self.assertFalse(review_verdict.is_opus("openrouter-claude-opus-5"))

    def test_an_earlier_nits_fixed_naming_a_main_commit_refuses(self):
        # r1 NITS-FIXED reviewed a commit already on main (whose tree has
        # an earlier step's Opus MERGE), r2 deepseek MERGE: the last round
        # passes, but the Opus MERGE is no review of this step.
        self.style()
        main_tip = git(self.repo, "rev-parse", "main")
        self.deciding(commit_id=main_tip, model=OPUS)
        self.recorded("--reviewed", main_tip, model=OPUS,
                      verdict="NITS-FIXED", round_number="1")
        self.deciding(round_number="2")

        self.assertIn("is on main", self.judge()[0])

    def test_a_nits_fixed_whose_reviewed_tree_ends_in_a_fix_refuses(self):
        self.style(commit_id=self.first)
        self.deciding(commit_id=self.first, model=OPUS, round_number="1")
        self.deciding(commit_id=self.first, model=OPUS, verdict="FIX",
                      round_number="2")
        self.style()
        self.recorded("--reviewed", self.first, model=OPUS,
                      verdict="NITS-FIXED")

        self.assertIn("no MERGE of", self.judge()[0])

    def test_an_opus_merge_then_a_deepseek_merge_of_the_reviewed_tree_stands(
            self):
        self.style(commit_id=self.first)
        self.deciding(commit_id=self.first, model=OPUS, round_number="1")
        self.deciding(commit_id=self.first, round_number="2")
        self.style()
        self.recorded("--reviewed", self.first, model=DEEPSEEK,
                      verdict="NITS-FIXED")

        self.assertIsNone(self.judge()[0])

    def test_a_block_resets_the_merges_before_it(self):
        self.style()
        self.deciding(model=OPUS, round_number="1")
        self.deciding(model=OPUS, verdict="BLOCK", round_number="2")
        self.deciding(round_number="3")

        self.assertIn("one-review-bar", self.judge()[0])

    def test_rounds_count_by_number_not_by_file_name(self):
        # "dcfs-reviewer-10.json" sorts before "dcfs-reviewer-2.json".
        self.style()
        self.deciding(model=OPUS, round_number="2")
        self.deciding(model=OPUS, verdict="FIX", round_number="10")

        self.assertIn("is FIX", self.judge()[0])

    def test_a_nits_fixed_two_levels_down_naming_a_main_commit_refuses(self):
        # tip: deepseek NITS-FIXED of first; first: Opus NITS-FIXED of a
        # commit on main (whose tree has an Opus MERGE), then a deepseek
        # MERGE. The tip's own check passes; the deeper one must not.
        self.style(commit_id=self.first)
        main_tip = git(self.repo, "rev-parse", "main")
        self.deciding(commit_id=main_tip, model=OPUS)
        self.recorded("--reviewed", main_tip, model=OPUS,
                      commit_id=self.first, verdict="NITS-FIXED",
                      round_number="1")
        self.deciding(commit_id=self.first, round_number="2")
        self.style()
        self.recorded("--reviewed", self.first, model=DEEPSEEK,
                      verdict="NITS-FIXED")

        self.assertIn("is on main", self.judge()[0])

    def test_an_opus_decides_even_when_the_table_rates_it_advisory(self):
        self.screen([(OPUS, name, "advisory") for name in self.SLICES])
        self.style()
        self.deciding(model=OPUS)

        self.assertIsNone(self.judge()[0])

    def test_the_refusal_names_the_models_of_the_merges(self):
        self.style(commit_id=self.first)
        self.deciding(commit_id=self.first)
        self.style()
        self.recorded("--reviewed", self.first, model=OPUS,
                      verdict="NITS-FIXED")

        self.assertIn(DEEPSEEK, self.judge()[0])

    def test_a_fact_check_by_any_model_is_not_held_to_the_bar(self):
        self.style()
        self.deciding(model=OPUS)
        self.recorded(model=DEEPSEEK, role="dcfs-fact-checker")

        self.assertIsNone(self.judge()[0])

    def test_a_style_merge_by_a_model_with_no_table_row_passes(self):
        self.style()
        self.deciding(model=OPUS)

        problem, trailers = self.judge()

        self.assertIsNone(problem)
        self.assertTrue(any(STYLE in line for line in trailers), trailers)


def premerge_no_answer():
    return review_verdict.premerge.NO_ANSWER


TEST_FILE = "docs/rows.tsv"


class DeletedLedgerRebasedTest(Repo):
    """The single review-findings file F854 removed: a branch that deletes
    it is a rebase like any other when its patch is unchanged (F1002)."""

    def test_a_deleted_old_ledger_carries_under_an_unchanged_patch(self):
        git(self.repo, "checkout", "-q", "main")
        commit(self.repo, "1.3: the old ledger",
               name="docs/plan/review-findings.tsv", text="row\n")
        git(self.repo, "checkout", "-q", "-b", "gone")
        git(self.repo, "rm", "-q", "docs/plan/review-findings.tsv")
        write(os.path.join(self.repo, "file"), "gone\n")
        git(self.repo, "commit", "-q", "-a", "-m", "1.4: delete it")
        old = git(self.repo, "rev-parse", "HEAD")
        self.recorded(commit_id=old)
        self.style(commit_id=old)
        git(self.repo, "checkout", "-q", "main")
        commit(self.repo, "1.5: main moves", name="other", text="o\n")
        git(self.repo, "checkout", "-q", "gone")
        git(self.repo, "rebase", "-q", "main")
        new = git(self.repo, "rev-parse", "HEAD")

        code, _, err = self.run_main(
            ["record", "--repo", self.repo, "--main", "main",
             "--commit", new, "--rebased-from", old])

        self.assertEqual((code, err), (0, ""))
        self.assertIsNone(self.judge(new)[0])


class RebasedTest(Repo):
    """A rebase onto a moved main makes a new tree; its verdicts are those of
    the reviewed commit when the patch is the same."""

    def setUp(self):
        super().setUp()
        self.recorded()
        self.style()
        git(self.repo, "checkout", "-q", "main")
        commit(self.repo, "1.3: main moves", name="other", text="o\n")
        git(self.repo, "checkout", "-q", "step")
        git(self.repo, "rebase", "-q", "main")
        self.rebased = git(self.repo, "rev-parse", "HEAD")

    def carry(self, *extra, new=None, old=None):
        return self.run_main(
            ["record", "--repo", self.repo, "--main", "main",
             "--commit", new or self.rebased,
             "--rebased-from", old or self.second, *extra])

    def test_the_same_patch_carries_the_verdicts_as_rebased(self):
        code, _, err = self.carry()

        self.assertEqual((code, err), (0, ""))
        new_tree = self.tree_of(self.rebased)
        entry = self.read_entry(tree=new_tree)
        self.assertEqual(
            (entry["commit"], entry["rebased_from"], entry["verdict"]),
            (self.rebased, self.second, "MERGE"))
        self.assertEqual(self.judge(self.rebased), (None, [
            "Reviewed-By: claude-opus-5-5 (dcfs-reviewer, MERGE)",
            "Reviewed-By: claude-sonnet-5-5 (dcfs-style-reviewer, MERGE)"]))

    def test_another_patch_is_refused(self):
        write(os.path.join(self.repo, "file"), "changed in the rebase\n")
        git(self.repo, "commit", "-q", "-a", "--amend", "--no-edit")
        changed = git(self.repo, "rev-parse", "HEAD")

        code, _, err = self.carry(new=changed)

        self.assertEqual(code, 1)
        self.assertIn("git patch-id --verbatim", err)
        self.assertFalse(os.path.exists(os.path.join(
            self.dashboard, "review", self.tree_of(changed))))

    def test_a_failing_patch_id_is_no_answer(self):
        real = review_verdict.git_bytes

        def failing(repo, *args, **kwargs):
            if args and args[0] == "patch-id":
                return 1, b""
            return real(repo, *args, **kwargs)

        with mock.patch.object(review_verdict, "git_bytes", failing):
            code, _, err = self.carry()

        self.assertEqual(code, 1)
        self.assertIn("no answer", err)
        self.assertFalse(os.path.exists(os.path.join(
            self.dashboard, "review", self.tree_of(self.rebased))))

    def test_an_old_commit_that_main_already_has_is_refused_as_empty(self):
        # OLD is an ancestor of main: its change over the merge base is
        # empty, and there is nothing to carry.
        code, _, err = self.carry(new=git(self.repo, "rev-parse", "main"),
                                  old=git(self.repo, "rev-parse", "main~1"))

        self.assertEqual(code, 1)
        self.assertIn("is empty", err)

    def test_a_patch_changed_only_in_whitespace_is_refused(self):
        # Indentation is code in Python, YAML and Makefiles: no reviewer read
        # the indented line.
        write(os.path.join(self.repo, "file"), "    2\n")
        git(self.repo, "commit", "-q", "-a", "--amend", "--no-edit")
        indented = git(self.repo, "rev-parse", "HEAD")

        code, _, err = self.carry(new=indented)

        self.assertEqual(code, 1)
        self.assertIn("git patch-id --verbatim", err)
        self.assertFalse(os.path.exists(os.path.join(
            self.dashboard, "review", self.tree_of(indented))))

    def amended(self, content):
        """The rebased commit with `file` holding the bytes `content`."""
        with open(os.path.join(self.repo, "file"), "wb") as f:
            f.write(content)
        git(self.repo, "commit", "-q", "-a", "--amend", "--no-edit")
        return git(self.repo, "rev-parse", "HEAD")

    def test_a_patch_changed_only_in_a_carriage_return_is_refused(self):
        # The reviewers read "2" followed by a line feed.
        crlf = self.amended(b"2\r\n")

        code, _, err = self.carry(new=crlf)

        self.assertEqual(code, 1)
        self.assertIn("git patch-id --verbatim", err)
        self.assertFalse(os.path.exists(os.path.join(
            self.dashboard, "review", self.tree_of(crlf))))

    def test_a_code_diff_that_is_not_utf8_is_refused_not_a_traceback(self):
        latin = self.amended(b"\xff\xfe\n")

        code, _, err = self.carry(new=latin)

        self.assertEqual(code, 1)
        self.assertFalse(os.path.exists(os.path.join(
            self.dashboard, "review", self.tree_of(latin))))

    def test_a_commit_whose_tree_may_not_merge_is_refused(self):
        self.recorded(verdict="FIX", round_number="2")

        code, _, err = self.carry()

        self.assertEqual(code, 1)
        self.assertIn("is FIX", err)

    def test_a_carry_that_conflicts_at_its_second_record_writes_none(self):
        # The records are carried in name order: the dcfs-reviewer's first,
        # then the style reviewer's, which the new tree holds as a FIX.
        self.style(commit_id=self.rebased, verdict="FIX")
        new_tree = self.tree_of(self.rebased)

        code, _, err = self.carry()

        self.assertEqual(code, 1)
        self.assertIn("is recorded as FIX", err)
        self.assertFalse(os.path.exists(self.entry_path(tree=new_tree)))
        self.assertEqual(self.read_entry(tree=new_tree, role=STYLE)["verdict"],
                         "FIX")

    def test_a_verdict_given_with_rebased_from_is_refused(self):
        code, _, err = self.carry("--verdict", "MERGE")

        self.assertEqual(code, 1)
        self.assertIn("--rebased-from", err)

    def test_a_commit_with_the_same_tree_is_refused(self):
        # Its records are the tree's already; a copy would point at itself.
        self.assertEqual(self.carry()[0], 0)
        git(self.repo, "commit", "-q", "--amend", "-m", "1.2: reworded")

        code, _, err = self.carry(new=git(self.repo, "rev-parse", "HEAD"),
                                  old=self.rebased)

        self.assertEqual(code, 1)
        self.assertIn("has the tree of --commit", err)

    def test_a_rebase_named_by_a_ref_or_an_unknown_id_is_refused(self):
        for old, why in (("HEAD", "name the commit by its id"),
                         ("0123456789abcdef", "is no commit of")):
            code, _, err = self.carry(old=old)
            self.assertEqual(code, 1, old)
            self.assertIn(why, err)

    def test_a_main_git_cannot_read_is_refused(self):
        code, _, err = self.run_main(
            ["record", "--repo", self.repo, "--main", "no-such-branch",
             "--commit", self.rebased, "--rebased-from", self.second])

        self.assertEqual(code, 1)
        self.assertIn("no answer", err)

    def test_judge_refuses_when_the_old_trees_verdicts_are_gone(self):
        self.assertEqual(self.carry()[0], 0)
        for name in os.listdir(os.path.join(self.dashboard, "review",
                                            self.tree)):
            os.remove(os.path.join(self.dashboard, "review", self.tree, name))

        problem, _ = self.judge(self.rebased)

        self.assertIn("rebased from %s" % self.second[:12], problem)


class MechanicalCarryTest(Repo):
    """A review is keyed by the delta (the branch's own +/- lines, F738),
    and a rebase that main's change is independent of needs no record
    carried by hand."""

    TEXT = "".join("line %d\n" % n for n in range(1, 21))

    def setUp(self):
        super().setUp()
        git(self.repo, "checkout", "-q", "main")
        for name in ("docs/a.txt", "formal/m.tla"):
            commit(self.repo, "1.3: " + name, name=name, text=self.TEXT)
        git(self.repo, "checkout", "-q", "-b", "work")
        self.reviewed = self.edit("docs/a.txt", 10)
        self.old_tree = self.tree_of(self.reviewed)

    def edit(self, name, line, text="changed\n"):
        lines = self.TEXT.splitlines(keepends=True)
        lines[line - 1] = text
        return commit(self.repo, "1.4: edit", name=name, text="".join(lines))

    def move_main(self, name, line, text="main's\n"):
        git(self.repo, "checkout", "-q", "main")
        tip = commit(self.repo, "1.5: main moves", name=name,
                     text=self.main_text(name, line, text))
        git(self.repo, "checkout", "-q", "work")
        return tip

    def main_text(self, name, line, text):
        lines = self.TEXT.splitlines(keepends=True)
        lines[line - 1] = text
        return "".join(lines)

    def rebase(self):
        git(self.repo, "rebase", "-q", "main")
        return git(self.repo, "rev-parse", "HEAD")

    def reviewed_by_both(self):
        self.recorded(commit_id=self.reviewed)
        self.style(commit_id=self.reviewed)

    def test_a_record_names_the_delta_and_the_base_it_was_read_on(self):
        self.recorded(commit_id=self.reviewed)

        entry = self.read_entry(tree=self.old_tree)
        found = review_verdict.delta_id(self.repo, "main", self.reviewed)
        self.assertEqual(found[1], git(self.repo, "rev-parse", "main"))
        self.assertEqual((entry["delta_id"], entry["base"]), found)

    def test_the_delta_id_ignores_context_and_sees_a_changed_line(self):
        before = review_verdict.delta_id(self.repo, "main", self.reviewed)
        self.move_main("docs/a.txt", 8)
        after = self.rebase()
        again = review_verdict.delta_id(self.repo, "main", after)
        # The context moved, the patch-id with it, and the delta did not.
        self.assertNotEqual(
            review_verdict.patch_id(self.repo, "main", self.reviewed),
            review_verdict.patch_id(self.repo, "main", after))
        self.assertEqual(before[0], again[0])
        other = self.edit("docs/a.txt", 10, "something else\n")
        self.assertNotEqual(
            before[0], review_verdict.delta_id(self.repo, "main", other)[0])

    def carried(self):
        self.reviewed_by_both()
        return review_verdict.judge(self.repo, self.dashboard, self.rebase(),
                                    "main")

    def test_a_move_of_other_files_is_a_mechanical_carry(self):
        self.move_main("docs/b.txt", 3)

        self.assertEqual(self.carried()[0], None)
        row, source = review_verdict.mechanical_carry(
            self.repo, self.dashboard, "HEAD", "main")
        self.assertEqual((row, source), ("no shared file", self.reviewed))

    def test_rebased_entries_carry_the_records_of_a_mechanically_carried_tree(
            self):
        # docs/rules/process/one-review-bar.md: the old tree stands by a
        # mechanical carry and has no record of its own; its source's records
        # are what the integrated tree needs, or step 4 must carry again on
        # another base.
        self.move_main("docs/b.txt", 3)
        self.reviewed_by_both()
        old = self.rebase()
        self.assertIsNone(review_verdict.judge(
            self.repo, self.dashboard, old, "main")[0])
        self.assertEqual(review_verdict.read_entries(
            self.dashboard, self.tree_of(old)), [])
        self.move_main("docs/a.txt", 1)
        new = self.rebase()

        entries = review_verdict.rebased_entries(
            self.repo, self.dashboard, new, old, "main", self.now)

        self.assertEqual(sorted((e["role"], e["rebased_from"])
                                for e in entries),
                         [(REVIEWER, old), (STYLE, old)])

    def test_a_move_of_far_lines_of_the_same_file_is_a_carry(self):
        self.move_main("docs/a.txt", 1)

        self.assertEqual(self.carried()[0], None)
        row, _ = review_verdict.mechanical_carry(
            self.repo, self.dashboard, "HEAD", "main")
        self.assertEqual(row, "disjoint hunks")

    def test_a_move_into_the_context_window_is_a_delta_read(self):
        # Gray's D1, 2026-11-07, and Main's ruling (msg 609, russ: one bar
        # for all code): main's change lands within the delta's context
        # window, so the reviewer reads main's change against the delta's
        # lines, not the branch again. Not a mechanical carry.
        self.move_main("docs/a.txt", 8)

        problem, _ = self.carried()

        self.assertIn("no review verdict is recorded", problem)
        self.assertIn("context window", problem)
        self.assertEqual(review_verdict.mechanical_carry(
            self.repo, self.dashboard, "HEAD", "main")[0], None)

    def test_a_move_next_to_the_delta_is_a_delta_read_too(self):
        tip = self.move_main("docs/a.txt", 11)

        why = review_verdict.independence(
            self.repo, git(self.repo, "merge-base", "main", self.reviewed),
            self.reviewed, tip)

        self.assertEqual(why[0], None)
        self.assertIn("context window", why[1])

    def test_a_move_of_a_changed_line_is_not_a_carry(self):
        tip = self.move_main("docs/a.txt", 10)

        why = review_verdict.independence(
            self.repo, git(self.repo, "merge-base", "main", self.reviewed),
            self.reviewed, tip)

        self.assertEqual(why[0], None)
        self.assertIn("changes lines 10 of docs/a.txt", why[1])

    def test_a_protocol_file_has_the_same_bar_as_any_other(self):
        # russ, 2026-11-07: "I want a high quality bar everywhere": the
        # rows do not depend on the path. Far from the delta it is a carry
        # (rows 1 and 2), within its context window a delta read.
        self.edit("formal/m.tla", 10)
        self.reviewed = git(self.repo, "rev-parse", "HEAD")
        self.move_main("formal/m.tla", 1)

        self.assertIsNone(self.carried()[0])
        self.assertEqual(review_verdict.mechanical_carry(
            self.repo, self.dashboard, "HEAD", "main")[0], "disjoint hunks")

    def test_a_protocol_file_moved_near_the_delta_is_a_delta_read(self):
        self.edit("formal/m.tla", 10)
        self.reviewed = git(self.repo, "rev-parse", "HEAD")
        self.move_main("formal/m.tla", 13)

        problem, _ = self.carried()

        self.assertIn("context window", problem)

    def test_a_move_of_other_files_carries_a_protocol_change_too(self):
        self.edit("formal/m.tla", 10)
        self.reviewed = git(self.repo, "rev-parse", "HEAD")
        self.move_main("docs/b.txt", 1)

        self.assertIsNone(self.carried()[0])

    ROWS = ["F%d\t2026-11-08\tx\ty\tz\topen\n" % n for n in range(1, 21)]

    def rows_edit(self, rows, name=TEST_FILE):
        return commit(self.repo, "1.4: rows", name=name,
                      text="".join(rows))

    def rows_branch(self):
        """main has the rows file; `work` (reviewed) edits the row of F3."""
        git(self.repo, "checkout", "-q", "main")
        self.rows_edit(self.ROWS)
        git(self.repo, "checkout", "-q", "-B", "work")
        rows = list(self.ROWS)
        rows[2] = rows[2].replace("open", "done: it landed")
        self.reviewed = self.rows_edit(rows)
        self.old_tree = self.tree_of(self.reviewed)

    def test_a_row_edit_is_carried_past_main_adding_rows(self):
        # Main, msg 629 (F738): a branch that edits a row lost a full
        # Opus and Argon round each time main moved. The edit is part of
        # the delta like any other line.
        self.rows_branch()
        git(self.repo, "checkout", "-q", "main")
        self.rows_edit(self.ROWS + ["F21\t2026-11-08\tx\ty\tz\topen\n"])
        git(self.repo, "checkout", "-q", "work")

        self.assertIsNone(self.carried()[0])
        self.assertEqual(review_verdict.mechanical_carry(
            self.repo, self.dashboard, "HEAD", "main")[0], "disjoint hunks")

    def test_a_row_edit_is_not_carried_past_an_edit_of_a_neighbour(
            self):
        self.rows_branch()
        git(self.repo, "checkout", "-q", "main")
        rows = list(self.ROWS)
        rows[4] = rows[4].replace("open", "done")
        self.rows_edit(rows)
        git(self.repo, "checkout", "-q", "work")

        problem, _ = self.carried()

        self.assertIn("context window", problem)

    def test_a_followups_row_file_is_carried_past_main_adding_another(self):
        # F853: one file per row, so two branches' rows are two files.
        def add_row(subject, n):
            return commit(self.repo, subject,
                          name="docs/plan/followups/F%d.tsv" % n,
                          text="F%d\t2026-11-11\tx\ty\tz\topen\n" % n)
        git(self.repo, "checkout", "-q", "main")
        add_row("1.3: a row", 1)
        git(self.repo, "checkout", "-q", "-B", "work")
        self.reviewed = add_row("1.4: a row", 2)
        self.old_tree = self.tree_of(self.reviewed)
        git(self.repo, "checkout", "-q", "main")
        add_row("1.5: a row", 3)
        git(self.repo, "checkout", "-q", "work")

        self.assertIsNone(self.carried()[0])

    def test_a_row_added_at_the_end_is_carried_past_a_row_main_adds_far_off(
            self):
        # No merge driver (F853 deleted the union one): main's row is
        # outside the branch's hunk's context window, so the two commute.
        git(self.repo, "checkout", "-q", "main")
        self.rows_edit(self.ROWS)
        git(self.repo, "checkout", "-q", "-B", "work")
        self.reviewed = self.rows_edit(
            self.ROWS + ["F22\t2026-11-08\tx\ty\tz\topen\n"])
        self.old_tree = self.tree_of(self.reviewed)
        git(self.repo, "checkout", "-q", "main")
        self.rows_edit(["F21\t2026-11-08\tx\ty\tz\topen\n"] + self.ROWS)
        git(self.repo, "checkout", "-q", "work")

        self.assertIsNone(self.carried()[0])

    def test_a_later_style_fix_stops_the_carry_from_an_older_pass(self):
        # Hamming's Opus round (msg 632): A passed both roles, a rebase B
        # got a style FIX, main moved again: A must not carry past it.
        self.move_main("docs/b.txt", 3)
        self.reviewed_by_both()
        second = self.rebase()
        self.now = "2026-11-03T12:00:00Z"
        self.recorded(commit_id=second)
        self.style(commit_id=second, verdict="FIX")
        self.move_main("docs/b.txt", 5)
        self.now = "2026-11-04T12:00:00Z"

        problem, _ = review_verdict.judge(self.repo, self.dashboard,
                                          self.rebase(), "main")

        self.assertIn("no review verdict is recorded", problem)
        self.assertIn("FIX", problem)

    def test_a_fix_in_the_same_second_as_a_pass_stops_the_carry(self):
        # The dates have one-second resolution: a tie is no order, so the
        # pass cannot be said to be the later round.
        self.move_main("docs/b.txt", 3)
        self.reviewed_by_both()
        second = self.rebase()
        self.recorded(commit_id=second)
        self.style(commit_id=second, verdict="FIX")
        self.move_main("docs/b.txt", 5)

        problem, _ = review_verdict.judge(self.repo, self.dashboard,
                                          self.rebase(), "main")

        self.assertIn("no review verdict is recorded", problem)
        self.assertIn("a later round of the delta was FIX", problem)

    def test_a_fix_dated_before_the_pass_still_stops_the_carry(self):
        # No clock orders the rounds: a FIX on the rebased tree stops the
        # carry whether its record is dated before or after the pass.
        self.move_main("docs/b.txt", 3)
        self.now = "2026-11-03T12:00:00Z"
        self.reviewed_by_both()
        second = self.rebase()
        self.now = "2026-11-02T12:00:00Z"
        self.recorded(commit_id=second)
        self.style(commit_id=second, verdict="FIX")
        self.move_main("docs/b.txt", 5)

        problem, _ = review_verdict.judge(self.repo, self.dashboard,
                                          self.rebase(), "main")

        self.assertIn("no review verdict is recorded", problem)
        self.assertIn("a later round of the delta was FIX", problem)

    def test_a_pass_after_a_fix_of_its_tree_ends_the_failure_by_round(self):
        # The rounds of a role on a tree are ordered by their round number,
        # whatever their dates say: round 2 passes though it is dated
        # before the FIX of round 1.
        self.move_main("docs/b.txt", 3)
        self.reviewed_by_both()
        second = self.rebase()
        self.now = "2026-11-03T12:00:00Z"
        self.recorded(commit_id=second)
        self.style(commit_id=second, verdict="FIX")
        self.now = "2026-11-02T12:00:00Z"
        self.style(commit_id=second, round_number="2")
        self.move_main("docs/b.txt", 5)

        problem, _ = review_verdict.judge(self.repo, self.dashboard,
                                          self.rebase(), "main")

        self.assertIsNone(problem)

    def test_a_record_that_cannot_be_read_stops_the_carry(self):
        self.move_main("docs/b.txt", 3)
        self.reviewed_by_both()
        where = os.path.join(self.dashboard, "review", "0" * 40)
        os.makedirs(where)
        with open(os.path.join(where, "dcfs-reviewer-1.json"), "w",
                  encoding="utf-8") as f:
            f.write("{not json")

        problem, _ = review_verdict.judge(self.repo, self.dashboard,
                                          self.rebase(), "main")

        self.assertIn("cannot be read", problem)

    def test_a_temporary_file_beside_a_record_does_not_stop_the_carry(self):
        self.move_main("docs/b.txt", 3)
        self.reviewed_by_both()
        review = os.path.join(self.dashboard, "review")
        for tree in os.listdir(review):
            with open(os.path.join(review, tree, ".tmp-x"), "w",
                      encoding="utf-8") as f:
                f.write("{half")

        problem, _ = review_verdict.judge(self.repo, self.dashboard,
                                          self.rebase(), "main")

        self.assertIsNone(problem)

    def test_a_refusal_names_the_file_that_cannot_be_read(self):
        self.move_main("docs/b.txt", 3)
        self.reviewed_by_both()
        where = os.path.join(self.dashboard, "review", "0" * 40)
        os.makedirs(where)
        with open(os.path.join(where, "x-1.json"), "w",
                  encoding="utf-8") as f:
            f.write("{not json")

        problem, _ = review_verdict.judge(self.repo, self.dashboard,
                                          self.rebase(), "main")

        self.assertIn("x-1.json", problem)

    def test_the_delta_ignores_the_users_diff_configuration(self):
        old = "".join(line + "\n" for line in (
            "{", "a", "}", "", "{", "b", "}", "", "{", "c", "}"))
        new = "".join(line + "\n" for line in (
            "{", "b", "}", "", "{", "a", "}", "", "{", "c", "}", "", "{",
            "d", "}"))
        for name in ("docs/algo.txt", "docs/\u00e9.txt"):
            with open(os.path.join(self.repo, name), "w",
                      encoding="utf-8") as f:
                f.write(old)
        git(self.repo, "add", "-A")
        git(self.repo, "commit", "-q", "-m", "1.5: old")
        before = git(self.repo, "rev-parse", "HEAD")
        for name in ("docs/algo.txt", "docs/\u00e9.txt"):
            with open(os.path.join(self.repo, name), "w",
                      encoding="utf-8") as f:
                f.write(new)
        git(self.repo, "commit", "-q", "-a", "-m", "1.5: new")
        tip = git(self.repo, "rev-parse", "HEAD")
        # The fixture is one where the two algorithms disagree.
        self.assertNotEqual(
            git(self.repo, "diff", "-U0", "--diff-algorithm=myers", before,
                tip, "--", "docs/algo.txt"),
            git(self.repo, "diff", "-U0", "--diff-algorithm=patience",
                before, tip, "--", "docs/algo.txt"))
        plain = review_verdict.delta_files(self.repo, before, tip)
        git(self.repo, "config", "diff.noprefix", "true")
        git(self.repo, "config", "diff.algorithm", "patience")
        git(self.repo, "config", "core.quotePath", "true")

        self.assertIn("docs/\u00e9.txt", plain)
        self.assertEqual(
            review_verdict.delta_files(self.repo, before, tip), plain)

    def test_a_later_fix_with_a_date_that_is_no_string_stops_the_carry(self):
        self.move_main("docs/b.txt", 3)
        self.reviewed_by_both()
        entry = self.read_entry(tree=self.old_tree)
        entry.update(tree="1" * 40, verdict="FIX", round=2, date=7)
        where = os.path.join(self.dashboard, "review", "1" * 40)
        os.makedirs(where)
        with open(os.path.join(where, "dcfs-reviewer-2.json"), "w",
                  encoding="utf-8") as f:
            json.dump(entry, f)

        problem, _ = review_verdict.judge(self.repo, self.dashboard,
                                          self.rebase(), "main")

        self.assertIn("dcfs-reviewer-2.json", problem)
        self.assertNotIn("carried mechanically", problem)

    def test_a_record_is_refused_when_git_gives_no_delta(self):
        with mock.patch.object(review_verdict, "delta_id",
                               return_value=None):
            with self.assertRaises(review_verdict.RecordError) as raised:
                review_verdict.make_entry(
                    self.repo, self.reviewed, "m", "dcfs-reviewer", "MERGE",
                    "1", None, "2026-11-02T12:00:00Z", main="main")

        self.assertIn("no delta", str(raised.exception))

    def test_a_mode_change_by_main_is_not_carried_past_far_lines(self):
        git(self.repo, "checkout", "-q", "main")
        path = os.path.join(self.repo, "docs/a.txt")
        os.chmod(path, 0o755)
        git(self.repo, "add", "docs/a.txt")
        git(self.repo, "commit", "-q", "-m", "1.5: mode")
        git(self.repo, "checkout", "-q", "work")
        self.move_main("docs/a.txt", 1)

        problem, _ = self.carried()

        self.assertIn("mode", problem)

    def test_a_different_change_with_the_same_lines_is_not_carried(self):
        # The delta_id is a multiset of +/- lines per file: two edits that
        # swap which line gets which text have the same one and are not the
        # same change. The carry must reproduce the branch's own tree.
        git(self.repo, "checkout", "-q", "main")
        git(self.repo, "checkout", "-q", "-b", "first")
        lines = self.TEXT.splitlines(keepends=True)
        lines[9], lines[11] = "other\n", "changed\n"
        reviewed = commit(self.repo, "1.4: edit", name="docs/a.txt",
                          text="".join(lines))
        git(self.repo, "checkout", "-q", "main")
        git(self.repo, "checkout", "-q", "-b", "swapped")
        lines[9], lines[11] = "changed\n", "other\n"
        swapped = commit(self.repo, "1.4: edit", name="docs/a.txt",
                         text="".join(lines))
        self.assertEqual(
            review_verdict.delta_id(self.repo, "main", reviewed),
            review_verdict.delta_id(self.repo, "main", swapped))
        self.recorded(commit_id=reviewed)
        self.style(commit_id=reviewed)

        problem, _ = review_verdict.judge(self.repo, self.dashboard, swapped,
                                          "main")

        self.assertIn("no review verdict is recorded", problem)
        self.assertIn("does not reproduce", problem)

    def test_a_removed_line_that_starts_with_dashes_is_part_of_the_delta(
            self):
        git(self.repo, "checkout", "-q", "main")
        commit(self.repo, "1.3: sql", name="docs/q.sql",
               text="-- one\n-- two\nselect 1;\n")
        ids = []
        for line in ("-- one\n", "-- two\n"):
            git(self.repo, "checkout", "-q", "-B", "q", "main")
            kept = "-- two\n" if line == "-- one\n" else "-- one\n"
            tip = commit(self.repo, "1.4: sql", name="docs/q.sql",
                         text=kept + "select 1;\n")
            ids.append(review_verdict.delta_id(self.repo, "main", tip)[0])
        self.assertNotEqual(*ids)

    def test_a_path_git_quotes_is_no_delta(self):
        # A header git writes quoted would file its lines under the file
        # before it: no answer, never a guess.
        git(self.repo, "checkout", "-q", "main")
        tip = commit(self.repo, "1.3: tab", name="docs/a\tb.txt", text="x\n")
        git(self.repo, "checkout", "-q", "-B", "q", "main~1")

        self.assertIsNone(review_verdict.delta_id(self.repo, "main~1", tip))

    def test_a_git_that_fails_gives_no_delta(self):
        with mock.patch.object(review_verdict, "git_bytes",
                               return_value=(128, b"")):
            self.assertIsNone(review_verdict.delta_id(
                self.repo, "main", self.reviewed))

    def test_a_newer_verdict_that_does_not_pass_stops_the_carry(self):
        self.move_main("docs/b.txt", 3)
        self.reviewed_by_both()
        second = self.rebase()
        self.now = "2026-11-03T12:00:00Z"
        self.recorded(commit_id=second, verdict="FIX")
        self.style(commit_id=second)
        self.move_main("docs/b.txt", 5)
        self.now = "2026-11-04T12:00:00Z"

        problem, _ = review_verdict.judge(self.repo, self.dashboard,
                                          self.rebase(), "main")

        self.assertIn("no review verdict is recorded", problem)
        self.assertIn("FIX", problem)

    def test_a_rebased_record_names_the_delta_on_its_new_base(self):
        self.move_main("docs/b.txt", 3)
        self.reviewed_by_both()
        new = self.rebase()
        code, _, err = self.run_main(
            ["record", "--repo", self.repo, "--main", "main", "--commit",
             new, "--rebased-from", self.reviewed])
        self.assertEqual((code, err), (0, ""))

        entry = self.read_entry(tree=self.tree_of(new))

        self.assertEqual(entry["base"], git(self.repo, "rev-parse", "main"))
        self.assertNotEqual(entry["base"], git(self.repo, "rev-parse",
                                               self.reviewed + "~1"))

    def tamper(self, **fields):
        """Rewrites every record of the reviewed tree with `fields`."""
        where = os.path.join(self.dashboard, "review", self.old_tree)
        for name in os.listdir(where):
            path = os.path.join(where, name)
            with open(path, encoding="utf-8") as f:
                entry = json.load(f)
            entry.update(fields)
            with open(path, "w", encoding="utf-8") as f:
                json.dump(entry, f)

    def test_a_record_whose_base_is_not_a_commit_is_not_carried(self):
        self.move_main("docs/b.txt", 3)
        self.reviewed_by_both()
        self.tamper(base="0123456789abcdef0123456789abcdef01234567")

        problem, _ = review_verdict.judge(self.repo, self.dashboard,
                                          self.rebase(), "main")

        self.assertIn("is no commit of the checkout", problem)

    def test_a_record_whose_base_is_not_behind_main_is_not_carried(self):
        self.move_main("docs/b.txt", 3)
        self.reviewed_by_both()
        self.tamper(base=self.second)

        problem, _ = review_verdict.judge(self.repo, self.dashboard,
                                          self.rebase(), "main")

        self.assertIn("is not behind this one", problem)

    def test_a_record_whose_delta_is_not_that_of_its_commit_is_not_carried(
            self):
        # A commit on the same base whose delta is another: the record
        # names a commit it does not describe.
        self.move_main("docs/b.txt", 3)
        self.reviewed_by_both()
        other = self.edit("docs/a.txt", 15)
        git(self.repo, "reset", "-q", "--hard", self.reviewed)
        self.tamper(commit=other, reviewed=other)

        problem, _ = review_verdict.judge(self.repo, self.dashboard,
                                          self.rebase(), "main")

        self.assertIn("is not the delta its record names", problem)

    def test_a_changed_delta_is_not_a_carry(self):
        self.move_main("docs/b.txt", 3)
        self.reviewed_by_both()
        self.rebase()
        self.edit("docs/a.txt", 15)

        problem, _ = review_verdict.judge(self.repo, self.dashboard, "HEAD",
                                          "main")

        self.assertIn("no review verdict is recorded", problem)

    def test_a_record_without_a_delta_is_not_carried(self):
        self.reviewed_by_both()
        for entry_dir in os.listdir(os.path.join(self.dashboard, "review")):
            for name in os.listdir(
                    os.path.join(self.dashboard, "review", entry_dir)):
                path = os.path.join(self.dashboard, "review", entry_dir, name)
                with open(path, encoding="utf-8") as f:
                    entry = json.load(f)
                for key in ("delta_id", "base"):
                    entry.pop(key)
                with open(path, "w", encoding="utf-8") as f:
                    json.dump(entry, f)
        self.move_main("docs/b.txt", 3)

        problem, _ = review_verdict.judge(self.repo, self.dashboard,
                                          self.rebase(), "main")

        self.assertIn("no review verdict is recorded", problem)

    def test_a_source_that_does_not_pass_is_not_carried(self):
        self.recorded(commit_id=self.reviewed, verdict="FIX")
        self.style(commit_id=self.reviewed)
        self.move_main("docs/b.txt", 3)

        problem, _ = review_verdict.judge(self.repo, self.dashboard,
                                          self.rebase(), "main")

        self.assertIn("no review verdict is recorded", problem)

    def test_show_says_which_row_held_and_whose_review_it_is(self):
        self.move_main("docs/a.txt", 1)
        self.reviewed_by_both()
        self.rebase()
        out, err = io.StringIO(), io.StringIO()

        code = review_verdict.main(
            ["show", "--repo", self.repo, "--main", "main", "--commit",
             "HEAD"], environ={"DCFS_DASHBOARD_DIR": self.dashboard},
            stdout=out, stderr=err)

        self.assertEqual((code, err.getvalue()), (0, ""))
        self.assertIn("carried mechanically (disjoint hunks) from %s"
                      % self.reviewed[:12], out.getvalue())


class RandomCarryTest(Repo):
    """A carried verdict never covers changed code (F856): random edits of
    one-line changes on the branch and on main, then the rebase. Whatever
    the draw, the verdicts carry exactly when main's change keeps clear of
    the branch's changed lines (and their context window) in the same file,
    and a carry reproduces the tree of the rebase. The seed of a failing
    draw is in the failure message: SEEDS replays it."""

    SEEDS = range(20261113, 20261113 + 40)
    # git's context window (the verdicts stand for a change this far from the
    # branch's lines or farther); fixed here, so a change of the constant is
    # a change of this test.
    CONTEXT = 3
    FILES = ("docs/a.txt", "docs/b.txt", "formal/m.tla")
    TEXT = "".join("line %d\n" % n for n in range(1, 31))

    def draw(self, rng):
        """{file: set of lines}."""
        edits = {}
        for name in rng.sample(self.FILES, rng.randint(1, 2)):
            edits[name] = set(rng.sample(range(1, 31), rng.randint(1, 3)))
        return edits

    def apply(self, edits, who):
        for name, lines in sorted(edits.items()):
            text = self.TEXT.splitlines(keepends=True)
            for n in lines:
                text[n - 1] = "%s changed line %d\n" % (who, n)
            commit(self.repo, "1.4: %s edits %s" % (who, name), name=name,
                   text="".join(text))

    def clear(self, mine, theirs):
        """Whether no line main changed is within CONTEXT of one the
        branch changed, in the same file."""
        return self.nearest(mine, theirs) > self.CONTEXT

    def nearest(self, mine, theirs):
        """The least distance between a line main changed and one the branch
        changed in the same file (infinite when no file is shared)."""
        return min((abs(a - b) for name in set(mine) & set(theirs)
                    for a in mine[name] for b in theirs[name]),
                   default=math.inf)

    def scenario(self, seed):
        rng = random.Random(seed)
        git(self.repo, "checkout", "-q", "-B", "main", self.start)
        git(self.repo, "checkout", "-q", "-B", "work")
        mine, theirs = self.draw(rng), self.draw(rng)
        self.apply(mine, "branch")
        reviewed = git(self.repo, "rev-parse", "HEAD")
        git(self.repo, "checkout", "-q", "main")
        self.apply(theirs, "main")
        git(self.repo, "checkout", "-q", "work")
        self.dashboard = os.path.join(self.tmp, "dashboard-%d" % seed)
        self.recorded(commit_id=reviewed)
        self.style(commit_id=reviewed)
        rebased = subprocess.run(
            ["git", "-C", self.repo, "rebase", "-q", "main"],
            capture_output=True, text=True,
            env={**os.environ, **GIT_IDENTITY})
        if rebased.returncode != 0:
            # Only a change on or next to a line of the branch conflicts: a
            # draw that should carry never vanishes here.
            git(self.repo, "rebase", "--abort")
            self.assertLessEqual(self.nearest(mine, theirs), 1,
                                 "seed %d: %s" % (seed, rebased.stderr))
            return None
        tip = git(self.repo, "rev-parse", "HEAD")
        problem, _ = review_verdict.judge(self.repo, self.dashboard, tip,
                                          "main")
        return mine, theirs, reviewed, tip, problem

    def setUp(self):
        super().setUp()
        self.tmp = os.path.dirname(self.repo)
        git(self.repo, "checkout", "-q", "main")
        for name in self.FILES:
            commit(self.repo, "1.3: " + name, name=name, text=self.TEXT)
        self.start = git(self.repo, "rev-parse", "HEAD")

    def test_verdicts_carry_exactly_when_main_keeps_clear_of_the_delta(self):
        carried = refused = 0
        for seed in self.SEEDS:
            with self.subTest(seed=seed):
                result = self.scenario(seed)
                if result is None:
                    continue
                mine, theirs, reviewed, tip, problem = result
                why = "seed %d: branch %s, main %s: %s" % (
                    seed, mine, theirs, problem)
                if self.clear(mine, theirs):
                    carried += 1
                    self.assertIsNone(problem, why)
                    self.assertTrue(review_verdict.reproduces(
                        self.repo, git(self.repo, "merge-base", "main",
                                       reviewed), "main", reviewed, tip),
                                    why)
                else:
                    refused += 1
                    self.assertIn("context window", problem or "", why)
        # The draws must exercise both sides, or the test proves nothing.
        self.assertGreater(carried, 3)
        self.assertGreater(refused, 3)


class TrailersTest(Repo):

    def test_trailers_join_the_trailer_block_and_replace_old_ones(self):
        # The final trailer block holds the model's Co-Authored-By trailer
        # (docs/rules/style/commit-body.md); the new ones go at its start.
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

    # A subject and a body paragraph that start like the trailer: text, not
    # trailers, for they are not the trailer block at the end of the message
    # (git-interpret-trailers(1)).
    TEXT = ("Reviewed-By: says who\n\n"
            "Reviewed-By: in a body paragraph\nis text.\n\n")

    def test_reviewed_by_text_outside_the_trailer_block_stays(self):
        new = review_verdict.with_trailers(
            self.repo, self.TEXT + "Reviewed-By: typed (r, MERGE)\n"
            "Co-Authored-By: x\n", ["Reviewed-By: a (r, MERGE)"])

        self.assertEqual(new, self.TEXT + "Reviewed-By: a (r, MERGE)\n"
                         "Co-Authored-By: x\n")

    def test_trailers_git_puts_outside_the_block_read_back_are_refused(self):
        # git-interpret-trailers(1) takes a paragraph of 25% trailers with a
        # Git-generated one as the block; split_trailer_block does not.
        with self.assertRaisesRegex(review_verdict.RecordError,
                                    "did not put the Reviewed-By"):
            review_verdict.with_trailers(
                self.repo, "s\n\nWhy.\nSigned-off-by: x <x@example.com>\n",
                ["Reviewed-By: a (r, MERGE)"])

    def test_reviewed_by_reads_the_trailer_block_only(self):
        self.assertEqual(review_verdict.reviewed_by(
            self.TEXT + "Co-Authored-By: x\n"), [])

    # A line that starts with whitespace continues the trailer above it
    # (git-interpret-trailers(1)): this one is part of the Co-Authored-By
    # value, not a Reviewed-By trailer.
    CONTINUED = "s\n\nWhy.\n\nCo-Authored-By: x\n  Reviewed-By: in its value\n"

    def test_a_continuation_line_is_no_reviewed_by_trailer(self):
        self.assertEqual(review_verdict.reviewed_by(self.CONTINUED), [])

    def test_a_continuation_line_that_starts_like_the_trailer_stays(self):
        new = review_verdict.with_trailers(
            self.repo, self.CONTINUED, ["Reviewed-By: a (r, MERGE)"])

        self.assertEqual(new, "s\n\nWhy.\n\nReviewed-By: a (r, MERGE)\n"
                         "Co-Authored-By: x\n  Reviewed-By: in its value\n")


class ShowTest(Repo):

    def show(self, rev):
        out, err = io.StringIO(), io.StringIO()
        code = review_verdict.main(
            ["show", "--repo", self.repo, "--main", "main", "--commit", rev],
            environ={"DCFS_DASHBOARD_DIR": self.dashboard},
            stdout=out, stderr=err)
        return code, out.getvalue(), err.getvalue()

    def test_show_prints_the_trailers_land_would_write(self):
        self.recorded()
        self.style()

        code, out, _ = self.show("HEAD")

        self.assertEqual(code, 0)
        self.assertIn(
            "Reviewed-By: claude-opus-5-5 (dcfs-reviewer, MERGE)\n", out)

    def test_show_without_a_verdict_says_why_and_exits_1(self):
        code, _, err = self.show("HEAD")

        self.assertEqual(code, 1)
        self.assertIn("no review verdict is recorded", err)


class NextTest(Repo):
    """`next`: what each review seat does next for a tip, so that a seat
    that said MERGE is not sent the branch again until the others have
    (docs/rules/process/review-seat-scheduling.md)."""

    def run_next(self, rev):
        out, err = io.StringIO(), io.StringIO()
        code = review_verdict.main(
            ["next", "--repo", self.repo, "--main", "main", "--commit", rev],
            environ={"DCFS_DASHBOARD_DIR": self.dashboard},
            stdout=out, stderr=err)
        return code, out.getvalue(), err.getvalue()

    def next_lines(self, rev=None):
        code, out, err = self.run_next(rev or "HEAD")
        self.assertEqual((code, err), (0, ""))
        return out.splitlines()

    def say(self, role, verdict, commit_id=None, round_number="1"):
        self.recorded(commit_id=commit_id or self.second, role=role,
                      model=OPUS if role == REVIEWER else SONNET,
                      verdict=verdict, round_number=round_number)

    def test_no_seat_has_reviewed_so_both_are_sent(self):
        self.assertEqual(self.next_lines(), [
            "SEND dcfs-reviewer", "SEND dcfs-style-reviewer"])

    def test_done_seats_do_not_say_may_merge_when_land_would_refuse(self):
        # A deciding MERGE of a model below the review bar is DONE for the
        # seat but not mergeable: the line is land's own refusal, so the
        # branch does not stall behind a "MAY MERGE" that land rejects.
        self.recorded(commit_id=self.second, role=REVIEWER, model=SONNET,
                      verdict="MERGE", round_number="1")
        self.say(STYLE, "MERGE")

        lines = self.next_lines()

        self.assertEqual(lines[:2], [
            "DONE dcfs-reviewer", "DONE dcfs-style-reviewer"])
        self.assertEqual(len(lines), 3)
        self.assertTrue(lines[2].startswith("NO MERGE: "), lines)

    def test_a_merge_on_an_older_tree_is_held_for_a_seat_not_yet_seen(self):
        self.say(REVIEWER, "MERGE", self.first)

        self.assertEqual(self.next_lines(), [
            "HOLD dcfs-reviewer: MERGE on %s, waits for "
            "dcfs-style-reviewer" % self.first[:12],
            "SEND dcfs-style-reviewer"])

    def test_every_seat_on_an_older_merge_gets_one_more_round(self):
        self.say(REVIEWER, "MERGE", self.first)
        self.say(STYLE, "MERGE", self.first)

        self.assertEqual(self.next_lines(), [
            "SEND dcfs-reviewer", "SEND dcfs-style-reviewer"])

    def test_a_merge_on_the_tip_is_done_and_the_older_one_is_sent(self):
        self.say(REVIEWER, "MERGE")
        self.say(STYLE, "MERGE", self.first)

        self.assertEqual(self.next_lines(), [
            "DONE dcfs-reviewer", "SEND dcfs-style-reviewer"])

    def test_a_fix_on_the_tip_waits_for_the_author_and_holds_the_merge(self):
        self.say(REVIEWER, "FIX")
        self.say(STYLE, "MERGE", self.first)

        self.assertEqual(self.next_lines(), [
            "FIX dcfs-reviewer: author fixes or answers first",
            "HOLD dcfs-style-reviewer: MERGE on %s, waits for "
            "dcfs-reviewer" % self.first[:12]])

    def test_a_fix_on_an_older_tree_is_sent_and_the_merge_held(self):
        self.say(REVIEWER, "FIX", self.first)
        self.say(STYLE, "MERGE", self.first)

        self.assertEqual(self.next_lines(), [
            "SEND dcfs-reviewer",
            "HOLD dcfs-style-reviewer: MERGE on %s, waits for "
            "dcfs-reviewer" % self.first[:12]])

    def test_a_block_on_an_older_tree_is_sent(self):
        self.say(REVIEWER, "BLOCK", self.first)
        self.say(STYLE, "MERGE")

        self.assertEqual(self.next_lines(), [
            "SEND dcfs-reviewer", "DONE dcfs-style-reviewer"])

    def test_every_seat_done_may_merge(self):
        self.say(REVIEWER, "MERGE")
        self.say(STYLE, "MERGE")

        self.assertEqual(self.next_lines(), [
            "DONE dcfs-reviewer", "DONE dcfs-style-reviewer", "MAY MERGE"])

    def test_the_latest_round_of_a_seat_decides(self):
        self.say(REVIEWER, "FIX", self.first, "1")
        self.say(REVIEWER, "MERGE", self.first, "2")
        self.say(STYLE, "MERGE")

        self.assertEqual(self.next_lines(), [
            "SEND dcfs-reviewer", "DONE dcfs-style-reviewer"])

    def test_the_latest_commit_with_a_verdict_decides(self):
        self.say(REVIEWER, "MERGE", self.first)
        self.say(REVIEWER, "FIX")
        self.say(STYLE, "MERGE")

        self.assertEqual(self.next_lines(), [
            "FIX dcfs-reviewer: author fixes or answers first",
            "DONE dcfs-style-reviewer"])

    def test_a_fact_checker_is_a_seat_only_when_it_has_a_record(self):
        self.say(REVIEWER, "MERGE")
        self.say(STYLE, "MERGE")
        self.recorded(commit_id=self.first, role="dcfs-fact-checker",
                      model=SONNET, verdict="MERGE")

        self.assertEqual(self.next_lines(), [
            "DONE dcfs-reviewer", "DONE dcfs-style-reviewer",
            "SEND dcfs-fact-checker"])

    def test_a_verdict_of_another_branch_is_no_seat_of_this_one(self):
        git(self.repo, "checkout", "-q", "-b", "other", "main")
        elsewhere = commit(self.repo, "1.9: other", text="o\n")
        self.recorded(commit_id=elsewhere, role="dcfs-fact-checker",
                      model=SONNET, verdict="MERGE")
        git(self.repo, "checkout", "-q", "step")

        self.assertEqual(self.next_lines(), [
            "SEND dcfs-reviewer", "SEND dcfs-style-reviewer"])

    def test_an_unreadable_record_is_no_answer_not_a_send(self):
        self.say(REVIEWER, "MERGE")
        self.say(STYLE, "MERGE")
        git(self.repo, "checkout", "-q", "main")
        commit(self.repo, "1.3: main moves", name="other", text="o\n")
        git(self.repo, "checkout", "-q", "step")
        git(self.repo, "rebase", "-q", "main")
        elsewhere = os.path.join(self.dashboard, "review", "0" * 40)
        os.makedirs(elsewhere)
        write(os.path.join(elsewhere, "dcfs-reviewer-1.json"), "not json")

        code, out, err = self.run_next("HEAD")

        self.assertEqual((code, out), (1, ""))
        self.assertIn("no answer", err)

    def test_a_tip_with_no_commits_to_review_is_no_answer(self):
        code, out, err = self.run_next("main")

        self.assertEqual((code, out), (1, ""))
        self.assertIn("no commits to review", err)
        self.assertIn("no answer", err)

    def test_a_rebase_carried_verdict_is_current_for_the_new_tip(self):
        self.say(REVIEWER, "MERGE")
        self.say(STYLE, "MERGE")
        git(self.repo, "checkout", "-q", "main")
        commit(self.repo, "1.3: main moves", name="other", text="o\n")
        git(self.repo, "checkout", "-q", "step")
        git(self.repo, "rebase", "-q", "main")
        rebased = git(self.repo, "rev-parse", "HEAD")
        self.run_main(["record", "--repo", self.repo, "--main", "main",
                       "--commit", rebased, "--rebased-from", self.second])

        self.assertEqual(self.next_lines(), [
            "DONE dcfs-reviewer", "DONE dcfs-style-reviewer", "MAY MERGE"])

    def test_a_mechanical_carry_is_current_for_every_seat(self):
        self.say(REVIEWER, "MERGE")
        self.say(STYLE, "MERGE")
        git(self.repo, "checkout", "-q", "main")
        commit(self.repo, "1.3: main moves", name="other", text="o\n")
        git(self.repo, "checkout", "-q", "step")
        git(self.repo, "rebase", "-q", "main")

        self.assertEqual(self.next_lines(), [
            "DONE dcfs-reviewer", "DONE dcfs-style-reviewer", "MAY MERGE"])

    def test_an_unreadable_record_is_no_answer(self):
        self.say(REVIEWER, "MERGE")
        with open(self.entry_path(), "w", encoding="utf-8") as f:
            f.write("{")
        out, err = io.StringIO(), io.StringIO()

        code = review_verdict.main(
            ["next", "--repo", self.repo, "--main", "main",
             "--commit", "HEAD"],
            environ={"DCFS_DASHBOARD_DIR": self.dashboard},
            stdout=out, stderr=err)

        self.assertEqual((code, out.getvalue()), (1, ""))
        self.assertIn("no answer", err.getvalue())


class RecordRunTest(Repo):
    """A review run records its own verdict from the reviewer's last line
    (Main, 2026-11-11, F877: the hand-typed MERGE of 2026-11-08 must not
    recur)."""

    def run_dir(self, report, model=OPUS, role=REVIEWER, commit_id=None):
        """A finished run: the note `note-run` wrote at launch, and the report
        the reviewer left."""
        directory = os.path.join(os.path.dirname(self.dashboard), "run")
        os.makedirs(directory, exist_ok=True)
        review_verdict.write_run_note(
            directory, self.repo, commit_id or self.second, role, model)
        if report is not None:
            with open(os.path.join(directory, "report.md"), "w",
                      encoding="utf-8") as f:
                f.write(report)
        return directory

    def record_run(self, directory):
        return self.run_main(["record-run", "--run", directory,
                              "--repo", self.repo, "--main", "main"])

    def entries(self):
        return review_verdict.read_entries(self.dashboard, self.tree)

    def test_the_last_line_records_the_verdict_of_the_run(self):
        # One role per word, so that each is round 1 of its own.
        for word, role in zip(("MERGE", "FIX", "BLOCK"),
                              review_verdict.ROLES):
            with self.subTest(word):
                directory = self.run_dir("Findings: none.\n\nVERDICT: %s\n"
                                         % word, role=role)

                code, _, err = self.record_run(directory)

                self.assertEqual((code, err), (0, ""))
                entry, = [e for e in self.entries() if e["role"] == role]
                self.assertEqual(
                    (entry["verdict"], entry["model"], entry["round"],
                     entry["commit"]),
                    (word, OPUS, 1, self.second))

    def test_the_model_is_the_chain_entry_as_the_table_names_it(self):
        directory = self.run_dir("VERDICT: MERGE\n",
                                 model="yubaba/qwen3.8-27b#medium")

        self.assertEqual(self.record_run(directory)[0], 0)

        self.assertEqual(self.entries()[0]["model"],
                         "yubaba-qwen3.8-27b-medium")

    def test_a_report_without_a_verdict_line_records_nothing(self):
        directory = self.run_dir("The change looks right to me.\n")

        code, _, err = self.record_run(directory)

        self.assertEqual(code, 1)
        self.assertIn("VERDICT", err)
        self.assertEqual(self.entries(), [])

    def test_a_verdict_line_that_is_not_the_last_records_nothing(self):
        directory = self.run_dir("VERDICT: MERGE\nOne more thing.\n")

        self.assertEqual(self.record_run(directory)[0], 1)
        self.assertEqual(self.entries(), [])

    def test_the_last_line_alone_decides(self):
        # Another line that says a verdict, in any form, is no part of it:
        # an "any dress" contract has no stopping point (Main, 2026-11-13,
        # F877: russ, 2026-11-12, "english is code").
        for earlier in ("VERDICT: FIX", "The diff quotes: VERDICT: BLOCK",
                        "**VERDICT: FIX**", "> Verdict: FIX",
                        "1. __Verdict__: FIX", "## Verdict:",
                        "Verdict reasoning: the arms are covered."):
            with self.subTest(earlier):
                directory = self.run_dir(
                    "%s\n\nThe findings follow.\n\nVERDICT: MERGE\n"
                    % earlier)

                recorded = len(self.entries())

                code, _, err = self.record_run(directory)

                self.assertEqual((code, err), (0, ""))
                latest = self.entries()[recorded:]
                self.assertEqual([e["verdict"] for e in latest], ["MERGE"])

    def test_a_last_line_in_marks_is_no_verdict(self):
        for last in ("**VERDICT: MERGE**", "Verdict: MERGE", "- VERDICT: FIX"):
            with self.subTest(last):
                directory = self.run_dir("Findings: none.\n\n%s\n" % last)

                self.assertEqual(self.record_run(directory)[0], 1)
                self.assertEqual(self.entries(), [])

    def test_a_note_that_is_truncated_or_lacks_a_key_records_nothing(self):
        for name, text in (("truncated", '{"commit": "abc'),
                           ("a missing key", '{"commit": "abc"}'),
                           ("not an object", "[]")):
            with self.subTest(name):
                directory = self.run_dir("VERDICT: MERGE\n")
                with open(os.path.join(directory, review_verdict.RUN_NOTE),
                          "w", encoding="utf-8") as f:
                    f.write(text)

                code, _, err = self.record_run(directory)

                self.assertEqual(code, 1)
                self.assertIn(review_verdict.RUN_NOTE, err)
                self.assertEqual(self.entries(), [])

    def test_an_unreadable_record_of_the_tree_records_nothing_more(self):
        self.style()
        directory = self.run_dir("VERDICT: MERGE\n")
        broken = os.path.join(self.dashboard, "review", self.tree,
                              "dcfs-fact-checker-1.json")
        with open(broken, "w", encoding="utf-8") as f:
            f.write("{")

        code, out, _ = self.record_run(directory)

        self.assertEqual(code, 1)
        self.assertNotIn("may merge", out)
        self.assertFalse(os.path.exists(self.entry_path()))

    def test_a_note_with_a_field_that_is_not_a_string_records_nothing(self):
        for field in ("commit", "tree", "role", "model"):
            with self.subTest(field):
                directory = self.run_dir("VERDICT: MERGE\n")
                path = os.path.join(directory, review_verdict.RUN_NOTE)
                with open(path, encoding="utf-8") as f:
                    note = json.load(f)
                note[field] = None
                with open(path, "w", encoding="utf-8") as f:
                    json.dump(note, f)

                code, _, err = self.record_run(directory)

                self.assertEqual(code, 1)
                self.assertIn(review_verdict.RUN_NOTE, err)
                self.assertEqual(self.entries(), [])

    def test_a_report_that_is_not_utf8_records_nothing(self):
        directory = self.run_dir(None)
        with open(os.path.join(directory, "report.md"), "wb") as f:
            f.write(b"caf\xe9\nVERDICT: MERGE\n")

        code, _, err = self.record_run(directory)

        self.assertEqual(code, 1)
        self.assertIn("report.md", err)
        self.assertEqual(self.entries(), [])

    def test_only_merge_fix_and_block_are_verdicts_of_a_run(self):
        for word in ("NITS-FIXED", "merge", "MERGE with nits", "PASS", ""):
            with self.subTest(word):
                directory = self.run_dir("VERDICT: %s\n" % word)

                self.assertEqual(self.record_run(directory)[0], 1)
                self.assertEqual(self.entries(), [])

    def test_a_run_with_no_report_records_nothing(self):
        directory = self.run_dir(None)

        code, _, err = self.record_run(directory)

        self.assertEqual(code, 1)
        self.assertIn("report.md", err)
        self.assertEqual(self.entries(), [])

    def test_a_run_with_no_note_records_nothing(self):
        directory = os.path.join(os.path.dirname(self.dashboard), "bare")
        os.makedirs(directory)
        with open(os.path.join(directory, "report.md"), "w",
                  encoding="utf-8") as f:
            f.write("VERDICT: MERGE\n")

        code, _, err = self.record_run(directory)

        self.assertEqual(code, 1)
        self.assertIn("review-run.json", err)
        self.assertEqual(self.entries(), [])

    def test_a_tree_that_moved_during_the_run_records_nothing(self):
        directory = self.run_dir("VERDICT: MERGE\n")
        commit(self.repo, "1.2: third", text="3\n")

        code, _, err = self.record_run(directory)

        self.assertEqual(code, 1)
        self.assertIn("moved", err)
        self.assertEqual(self.entries(), [])

    def test_a_second_run_on_the_tree_is_the_next_round(self):
        self.recorded(model=OPUS, verdict="FIX")
        directory = self.run_dir("VERDICT: MERGE\n")

        self.assertEqual(self.record_run(directory)[0], 0)

        self.assertEqual([e["round"] for e in self.entries()
                          if e["role"] == REVIEWER], [1, 2])

    def test_note_run_writes_the_note_the_record_reads(self):
        directory = os.path.join(os.path.dirname(self.dashboard), "noted")
        os.makedirs(directory)

        code, _, err = self.run_main([
            "note-run", "--run", directory, "--repo", self.repo,
            "--commit", "HEAD", "--role", REVIEWER, "--model",
            "max/claude-opus-5-5#high"])

        self.assertEqual((code, err), (0, ""))
        with open(os.path.join(directory, review_verdict.RUN_NOTE),
                  encoding="utf-8") as f:
            note = json.load(f)
        self.assertEqual(
            note, {"commit": self.second, "tree": self.tree,
                   "role": REVIEWER,
                   "model": "max-claude-opus-5-5-high"})

    def test_note_run_refuses_a_seat_held_after_its_merge(self):
        # russ's rule (review-seat-scheduling.md): a seat that said MERGE is
        # sent nothing until the others say MERGE, so its run is not noted.
        self.recorded(commit_id=self.first, role=REVIEWER, model=OPUS,
                      verdict="MERGE", round_number="1")
        directory = os.path.join(os.path.dirname(self.dashboard), "noted")
        os.makedirs(directory)

        code, _, err = self.run_main([
            "note-run", "--run", directory, "--repo", self.repo,
            "--main", "main", "--commit", "HEAD", "--role", REVIEWER,
            "--model", OPUS])

        self.assertEqual(code, 1)
        self.assertIn("is held until", err)
        self.assertIn("dcfs-style-reviewer", err)
        self.assertEqual(os.listdir(directory), [])

    def test_note_run_notes_a_seat_the_others_wait_for(self):
        self.recorded(commit_id=self.first, role=REVIEWER, model=OPUS,
                      verdict="MERGE", round_number="1")
        directory = os.path.join(os.path.dirname(self.dashboard), "noted")
        os.makedirs(directory)

        code, _, err = self.run_main([
            "note-run", "--run", directory, "--repo", self.repo,
            "--main", "main", "--commit", "HEAD", "--role", STYLE,
            "--model", "claude-haiku-5-5"])

        self.assertEqual((code, err), (0, ""))
        self.assertEqual(os.listdir(directory), [review_verdict.RUN_NOTE])

    def test_note_run_of_no_commit_writes_nothing(self):
        directory = os.path.join(os.path.dirname(self.dashboard), "noted")
        os.makedirs(directory)

        code, _, err = self.run_main([
            "note-run", "--run", directory, "--repo", self.repo,
            "--commit", "no-such-ref", "--role", REVIEWER,
            "--model", OPUS])

        self.assertEqual(code, 1)
        self.assertIn("no-such-ref", err)
        self.assertEqual(os.listdir(directory), [])

    def test_note_run_refuses_a_model_no_record_can_hold(self):
        directory = os.path.join(os.path.dirname(self.dashboard), "nomodel")
        os.makedirs(directory)

        code, _, err = self.run_main([
            "note-run", "--run", directory, "--repo", self.repo,
            "--commit", "HEAD", "--role", REVIEWER, "--model", "###"])

        self.assertEqual(code, 1)
        self.assertIn("--model", err)
        self.assertEqual(os.listdir(directory), [])

    def test_note_run_into_a_path_it_cannot_make_says_so(self):
        blocker = os.path.join(os.path.dirname(self.dashboard), "file")
        with open(blocker, "w", encoding="utf-8") as f:
            f.write("not a directory\n")

        code, _, err = self.run_main([
            "note-run", "--run", os.path.join(blocker, "run"), "--repo",
            self.repo, "--commit", "HEAD", "--role", REVIEWER, "--model",
            OPUS])

        self.assertEqual(code, 1)
        self.assertIn("review_verdict:", err)

    def test_a_note_the_record_refuses_records_nothing_and_says_why(self):
        directory = self.run_dir("VERDICT: MERGE\n")
        path = os.path.join(directory, review_verdict.RUN_NOTE)
        with open(path, encoding="utf-8") as f:
            note = json.load(f)
        note["model"] = "two words"
        with open(path, "w", encoding="utf-8") as f:
            json.dump(note, f)

        code, _, err = self.record_run(directory)

        self.assertEqual(code, 1)
        self.assertIn("--model", err)
        self.assertEqual(self.entries(), [])

    def test_the_land_line_of_a_detached_head_says_land_head(self):
        self.style()
        directory = self.run_dir("VERDICT: MERGE\n")
        git(self.repo, "checkout", "-q", "--detach")

        code, out, _ = self.record_run(directory)

        self.assertEqual(code, 0)
        self.assertIn("may merge: land HEAD\n", out)

    def test_note_run_and_record_run_refuse_a_directory_that_is_no_repo(self):
        directory = self.run_dir("VERDICT: MERGE\n")
        for argv in (["note-run", "--commit", "HEAD", "--role", REVIEWER,
                      "--model", OPUS],
                     ["record-run"]):
            with self.subTest(argv[0]):
                code, _, err = self.run_main(
                    argv + ["--run", directory, "--repo", "/nonexistent"])

                self.assertEqual(code, 1)
                self.assertIn("is no git checkout", err)
                self.assertEqual(self.entries(), [])

    def test_the_record_that_completes_the_tree_says_to_land_it(self):
        self.style()
        directory = self.run_dir("VERDICT: MERGE\n")

        code, out, _ = self.record_run(directory)

        self.assertEqual(code, 0)
        self.assertIn("may merge: land step", out)

    def test_a_record_that_leaves_the_tree_incomplete_does_not(self):
        directory = self.run_dir("VERDICT: MERGE\n")

        code, out, _ = self.record_run(directory)

        self.assertEqual(code, 0)
        self.assertNotIn("may merge", out)

    def test_a_fix_does_not_say_to_land(self):
        self.style()
        directory = self.run_dir("VERDICT: FIX\n")

        code, out, _ = self.record_run(directory)

        self.assertEqual(code, 0)
        self.assertNotIn("may merge", out)

    def test_the_record_stands_in_judge_like_a_typed_one(self):
        self.style()
        directory = self.run_dir("VERDICT: MERGE\n")

        self.assertEqual(self.record_run(directory)[0], 0)

        self.assertIsNone(self.judge()[0])


# What stands in for model_chain.py: `pick ROLE` prints the entry the file
# FAKE_PICKS gives the role (exit 2, as an exhausted chain, when it gives
# none), `pick ROLE --only ...` the entry it gives as "among", `show` the
# text it gives as "show", and `foreman-args ENTRY` the flags of that
# entry, with foreman's --role when it is given one, as the real one adds
# it. Each call's arguments are a line of the file FAKE_CHAIN_CALLS names,
# when it names one.
FAKE_CHAIN = """\
import json, os, sys
if os.environ.get("FAKE_CHAIN_CALLS"):
    with open(os.environ["FAKE_CHAIN_CALLS"], "a", encoding="utf-8") as f:
        f.write(json.dumps(sys.argv[1:]) + "\\n")
if sys.argv[1] == "show":
    with open(os.environ["FAKE_PICKS"], encoding="utf-8") as f:
        sys.stdout.write(json.load(f)["show"])
elif sys.argv[1] == "pick":
    with open(os.environ["FAKE_PICKS"], encoding="utf-8") as f:
        entry = json.load(f).get(
            "among" if "--only" in sys.argv else sys.argv[2])
    if entry is None:
        sys.stderr.write("role %s: every model is exhausted\\n" % sys.argv[2])
        sys.exit(2)
    print(entry)
    print("non-deciding some/other-model")
else:
    print("--backend opencode")
    print("--model " + sys.argv[2])
    if "--role" in sys.argv:
        print("--role " + sys.argv[sys.argv.index("--role") + 1])
"""

# What stands in for foreman.py: it appends its arguments to FAKE_CALLS,
# leaves FAKE_REPORT as report.md under --out and exits FAKE_STATUS.
FAKE_FOREMAN = """\
import json, os, sys
with open(os.environ["FAKE_CALLS"], "a", encoding="utf-8") as f:
    f.write(json.dumps(sys.argv[1:]) + "\\n")
out = sys.argv[sys.argv.index("--out") + 1]
with open(os.path.join(out, "report.md"), "w", encoding="utf-8") as f:
    f.write(os.environ["FAKE_REPORT"])
sys.exit(int(os.environ.get("FAKE_STATUS", "0")))
"""

DEEPSEEK_ENTRY = "opencode-go/deepseek-v4-pro"
AGY_OPUS_ENTRY = "agy/claude-opus-5-5-medium"
API_OPUS_ENTRY = "api/claude-opus-5-5"
# This is what `model_chain.py show` prints of three roles, as cmd_show
# writes it.
SHOWN = """\
dcfs-style-reviewer:
  1. agy/claude-opus-5-5-high [subscription] available
dcfs-reviewer:
  1. opencode-go/deepseek-v4-pro [paid] available
  2. agy/claude-opus-5-5-medium [subscription] available
  3. api/claude-opus-5-5 [paid] exhausted api until cleared (a reason)
  4. non-deciding max/claude-opus-5-5 [subscription] available
dcfs-rules-reviewer:
  1. max/claude-opus-5-5#medium [subscription] available
"""
KIMI_ENTRY = "opencode-go/kimi-k3"
FACT_CHECKER = "dcfs-fact-checker"


class SendTest(Repo):
    """`send` starts the round `next` lists, and `seat` is one seat of it.

    A seat is the note, the review and its record, with no coordinator
    between.
    """

    def setUp(self):
        super().setUp()
        self.tmp = os.path.dirname(self.dashboard)
        self.runs = os.path.join(self.tmp, "runs")
        self.calls = os.path.join(self.tmp, "calls.jsonl")
        self.picks = os.path.join(self.tmp, "picks.json")
        self.pick({REVIEWER: DEEPSEEK_ENTRY, STYLE: KIMI_ENTRY})
        self.commands = []
        for name, text in (("model-chain", FAKE_CHAIN),
                           ("foreman", FAKE_FOREMAN)):
            path = os.path.join(self.tmp, name.replace("-", "_") + ".py")
            write(path, text)
            self.commands += ["--%s-cmd" % name,
                              "%s -I %s" % (sys.executable, path)]
        self.environ = {
            "DCFS_DASHBOARD_DIR": self.dashboard, "FAKE_CALLS": self.calls,
            "FAKE_PICKS": self.picks, "FAKE_REPORT": "VERDICT: FIX\n",
            "PATH": os.environ["PATH"], **GIT_IDENTITY}
        self.spawned = []

    def pick(self, picks):
        write(self.picks, json.dumps(picks))

    def spawn(self, argv, **kwargs):
        self.spawned.append((argv, kwargs))
        return mock.Mock(pid=4242)

    def send(self, *extra, label="r1"):
        out, err = io.StringIO(), io.StringIO()
        code = review_verdict.main(
            ["send", "--repo", self.repo, "--main", "main", "--label", label,
             "--out", self.runs, *self.commands, *extra],
            environ=self.environ, stdout=out, stderr=err,
            now=lambda: self.now, spawn=self.spawn)
        return code, out.getvalue(), err.getvalue()

    def seat(self, role=REVIEWER, entry=DEEPSEEK_ENTRY, label="r1",
             brief="Review it.\n", commit_id=None, **environ):
        run = os.path.join(self.runs, "%s-%s" % (label, role))
        os.makedirs(run, exist_ok=True)
        write(os.path.join(run, review_verdict.BRIEF_FILE), brief)
        out, err = io.StringIO(), io.StringIO()
        code = review_verdict.main(
            ["seat", "--repo", self.repo, "--main", "main", "--run", run,
             "--commit", commit_id or self.second,
             "--role", role, "--entry", entry, "--step", label + "-seat",
             *self.commands],
            environ=dict(self.environ, **environ), stdout=out,
            stderr=err, now=lambda: self.now)
        return code, out.getvalue(), err.getvalue(), run

    def foreman_calls(self):
        try:
            with open(self.calls, encoding="utf-8") as f:
                return [json.loads(line) for line in f]
        except FileNotFoundError:
            return []

    def export(self, name, label="r1"):
        path = os.path.join(self.repo, ".review", label, name)
        with open(path, encoding="utf-8") as f:
            return f.read()

    def test_send_starts_every_seat_that_next_lists_as_send(self):
        code, out, err = self.send()

        self.assertEqual((code, err), (0, ""))
        self.assertEqual(
            out.splitlines(),
            ["SEND %s: sent to %s, run %s" % (
                role, entry, os.path.join(self.runs, "r1-" + role))
             for role, entry in ((REVIEWER, DEEPSEEK_ENTRY),
                                 (STYLE, KIMI_ENTRY))])
        self.assertEqual(len(self.spawned), 2)
        for (argv, kwargs), (role, entry) in zip(
                self.spawned, ((REVIEWER, DEEPSEEK_ENTRY),
                               (STYLE, KIMI_ENTRY))):
            run = os.path.join(self.runs, "r1-" + role)
            self.assertEqual(
                argv[:4],
                [sys.executable, "-I",
                 os.path.abspath(review_verdict.__file__), "seat"])
            # The commit is the one whose exports the seat reads, by its
            # id: HEAD may have moved by the time the seat starts.
            self.assertEqual(
                argv[4:],
                ["--repo", self.repo, "--main", "main", "--run", run,
                 "--commit", self.second,
                 "--role", role, "--entry", entry, "--step", "r1-" + role,
                 *self.commands])
            # Its own session: the seat outlives the command that sent it.
            self.assertTrue(kwargs["start_new_session"])
            self.assertEqual(kwargs["stdin"], subprocess.DEVNULL)
            self.assertTrue(os.path.isfile(os.path.join(run, "seat.log")))

    def test_send_exports_what_a_seat_without_a_shell_reads(self):
        write(os.path.join(self.repo, "docs/rules/a-rule.md"), "branch's\n")
        git(self.repo, "add", "-A")
        git(self.repo, "commit", "-q", "-m", "1.2: a rule of the branch")
        git(self.repo, "checkout", "-q", "main")
        write(os.path.join(self.repo, "docs/rules/a-rule.md"), "main's\n")
        write(os.path.join(self.repo, "AGENTS.md"), "agents\n")
        git(self.repo, "add", "-A")
        git(self.repo, "commit", "-q", "-m", "1.1: main's rules")
        git(self.repo, "checkout", "-q", "step")
        tip = git(self.repo, "rev-parse", "HEAD")
        base = git(self.repo, "merge-base", "main", "HEAD")

        self.assertEqual(self.send()[0], 0)

        # The tip as committed, and the rules as main has them: a branch
        # is judged by the rules in force, not by its own.
        self.assertEqual(self.export("tip/docs/rules/a-rule.md"), "branch's\n")
        self.assertEqual(self.export("rules/docs/rules/a-rule.md"),
                         "main's\n")
        self.assertEqual(self.export("rules/AGENTS.md"), "agents\n")
        self.assertEqual(
            self.export("branch.diff"),
            git(self.repo, "diff", base, tip) + "\n")
        self.assertIn("1.2: first", self.export("commits.diff"))
        self.assertLess(self.export("commits.diff").index("1.2: first"),
                        self.export("commits.diff").index("1.2: second"))
        self.assertEqual(self.export("files").split(),
                         ["docs/rules/a-rule.md", "file"])
        self.assertIn("docs/rules/a-rule.md", self.export("tree").split())
        self.assertIn("1.2: a rule of the branch", self.export("log"))

    def test_the_brief_names_the_commits_the_exports_and_the_last_line(self):
        self.assertEqual(self.send()[0], 0)

        folder = os.path.join(self.repo, ".review", "r1")
        for role, rules in (
                (REVIEWER, "docs/rules/reviewer-correctness.md"),
                (STYLE, "docs/rules/reviewer-style-review.md")):
            with open(os.path.join(self.runs, "r1-" + role,
                                   review_verdict.BRIEF_FILE),
                      encoding="utf-8") as f:
                brief = f.read()
            for said in (role, self.second, self.base, folder,
                         os.path.join(folder, "rules", rules),
                         "VERDICT: MERGE", "VERDICT: FIX"):
                self.assertIn(said, brief, role)
            # A first round has no earlier commit to compare with.
            self.assertNotIn("delta-", brief)
            # foreman.py asks every worker for a last line JOB-COMPLETE
            # and fails a run without it: "the verdict last" alone made a
            # reviewer leave it out (run f1328s1-dcfs-reviewer).
            self.assertIn("JOB-COMPLETE", brief, role)
            self.assertNotIn("as the last line, alone", brief)
            # reviewed-slices.md 3a, which a seat does not apply unasked:
            # it returned FIX for the wording of bodies already reviewed.
            self.assertIn(
                "A style-only fault in the message of a reviewed commit, "
                "one no history check refuses, that states nothing false "
                "and that no tool would act wrongly on (row F1294), stands",
                " ".join(brief.split()), role)
            # The brief points at 3a's conditions and adds no rule of
            # its own: a message fault stands only as 3a says.
            self.assertNotIn("is not a finding", brief, role)
            self.assertIn("docs/rules/process/reviewed-slices.md 3a says "
                          "when the wording of a commit message that",
                          " ".join(brief.split()), role)

    def test_the_authors_answers_reach_every_seat_of_the_round(self):
        # A finding the author declines, or a question, is answered where
        # the seat reads it: no coordinator carries it.
        answers = os.path.join(self.tmp, "answers.md")
        write(answers, "Finding 2 is declined: the commit was sent.\n")

        self.assertEqual(self.send("--answers", answers)[0], 0)

        for role in (REVIEWER, STYLE):
            with open(os.path.join(self.runs, "r1-" + role,
                                   review_verdict.BRIEF_FILE),
                      encoding="utf-8") as f:
                brief = f.read()
            self.assertIn("The author's answers to earlier findings", brief)
            self.assertIn("Finding 2 is declined: the commit was sent.",
                          brief)

    def test_a_brief_without_answers_has_no_section_for_them(self):
        self.assertEqual(self.send()[0], 0)

        with open(os.path.join(self.runs, "r1-" + REVIEWER,
                               review_verdict.BRIEF_FILE),
                  encoding="utf-8") as f:
            self.assertNotIn("The author's answers", f.read())

    def test_answers_that_cannot_be_read_send_nothing(self):
        code, out, err = self.send(
            "--answers", os.path.join(self.tmp, "no-such-file"))

        self.assertEqual((code, out), (1, ""))
        self.assertIn("no-such-file", err)
        self.assertEqual(self.spawned, [])
        self.assertFalse(os.path.exists(
            os.path.join(self.repo, ".review", "r1")))

    def test_answers_that_are_no_text_send_nothing(self):
        # Not UTF-8: reading it raises a ValueError, which is no OSError.
        answers = os.path.join(self.tmp, "answers.bin")
        with open(answers, "wb") as f:
            f.write(b"declined \xff\xfe\n")

        code, out, err = self.send("--answers", answers)

        self.assertEqual((code, out), (1, ""))
        self.assertIn("answers.bin", err)
        self.assertEqual(self.spawned, [])

    def test_answers_are_a_round_for_a_seat_that_said_fix_on_this_tree(self):
        # review-seat-scheduling.md: a seat whose FIX is on the tip's tree
        # is sent nothing until the author has fixed or answered, and "a
        # round that reads those answers on the same tree is sent to it".
        self.recorded(verdict="FIX")
        self.style()
        answers = os.path.join(self.tmp, "answers.md")
        write(answers, "Finding 1 is declined, for this reason.\n")

        code, out, err = self.send()

        self.assertEqual((code, err, self.spawned), (0, "", []))
        self.assertEqual(out.splitlines(), [
            "FIX %s: author fixes or answers first" % REVIEWER,
            "DONE " + STYLE])

        code, out, err = self.send("--answers", answers)

        self.assertEqual((code, err), (0, ""))
        run = os.path.join(self.runs, "r1-" + REVIEWER)
        self.assertEqual(out.splitlines(), [
            "FIX %s: answers sent to %s, run %s" % (
                REVIEWER, DEEPSEEK_ENTRY, run),
            "DONE " + STYLE])
        self.assertEqual([argv[argv.index("--role") + 1]
                          for argv, _ in self.spawned], [REVIEWER])
        with open(os.path.join(run, review_verdict.BRIEF_FILE),
                  encoding="utf-8") as f:
            brief = f.read()
        self.assertIn("Finding 1 is declined, for this reason.", brief)
        # The seat read this very commit: there is no difference to show.
        self.assertNotIn("delta-", brief)
        self.assertFalse(os.path.exists(os.path.join(
            self.repo, ".review", "r1", "delta-%s.diff" % REVIEWER)))

    def decider_round(self):
        """Sends a round with a chain of four entries.

        Three are deciding entries, two of them Opus, and the fourth is
        non-deciding. Returns what `send` gave and how the chain tool was
        called.
        """
        self.pick({REVIEWER: DEEPSEEK_ENTRY, STYLE: KIMI_ENTRY,
                   "among": API_OPUS_ENTRY, "show": SHOWN})
        asked = os.path.join(self.tmp, "chain-calls.jsonl")
        self.environ["FAKE_CHAIN_CALLS"] = asked
        result = self.send()
        if not os.path.exists(asked):
            return result, []
        with open(asked, encoding="utf-8") as f:
            return result, [json.loads(line) for line in f]

    def test_a_merge_that_may_not_decide_is_followed_by_one_that_may(self):
        # one-review-bar.md: a MERGE of a model that holds no deciding
        # status does not decide a step, so both seats DONE is NO MERGE
        # until a model that may decide has read the tree.
        self.recorded(model=review_verdict.run_model(DEEPSEEK_ENTRY))
        self.style()

        (code, out, err), asked = self.decider_round()

        self.assertEqual((code, err), (0, ""))
        run = os.path.join(self.runs, "r1-" + REVIEWER)
        self.assertEqual(out.splitlines(), [
            "SEND %s: sent to %s, run %s" % (REVIEWER, API_OPUS_ENTRY, run),
            "DONE " + STYLE])
        self.assertEqual(
            [argv[argv.index("--entry") + 1] for argv, _ in self.spawned],
            [API_OPUS_ENTRY])
        # The pick is among the role's deciding entries whose model may
        # decide alone: neither the DeepSeek entry, nor the one the chain
        # lists as non-deciding, nor another role's.
        self.assertEqual(asked, [
            ["show"],
            ["pick", REVIEWER, "--only", AGY_OPUS_ENTRY,
             "--only", API_OPUS_ENTRY]])

    def test_a_tip_after_such_a_merge_goes_to_a_model_that_may_decide(self):
        # The cheaper model found nothing on the earlier commit: a second
        # round by it on the tip would end where the first did.
        self.recorded(commit_id=self.first,
                      model=review_verdict.run_model(DEEPSEEK_ENTRY))
        self.style(commit_id=self.first)

        (code, out, err), asked = self.decider_round()

        self.assertEqual((code, err), (0, ""))
        self.assertEqual(
            [argv[argv.index("--entry") + 1] for argv, _ in self.spawned],
            [API_OPUS_ENTRY, KIMI_ENTRY])
        self.assertIn(["pick", STYLE], asked)

    def test_such_a_merge_on_the_tip_waits_for_the_other_seats(self):
        # review-seat-scheduling.md: "After a reviewer says MERGE, send it
        # nothing until every other seat has said MERGE". The model that
        # may decide reads the tree once the style seat is DONE.
        self.recorded(model=review_verdict.run_model(DEEPSEEK_ENTRY))

        (code, out, err), _ = self.decider_round()

        self.assertEqual((code, err), (0, ""))
        self.assertEqual(
            [argv[argv.index("--role") + 1] for argv, _ in self.spawned],
            [STYLE])
        self.assertEqual(out.splitlines()[0], "DONE " + REVIEWER)

    def test_a_merge_of_opus_is_not_sent_again(self):
        self.recorded()
        self.style()

        (code, out, err), asked = self.decider_round()

        self.assertEqual((code, err, self.spawned), (0, "", []))
        self.assertEqual(out.splitlines(), [
            "DONE " + REVIEWER, "DONE " + STYLE, review_verdict.MAY_MERGE])

    def test_a_chain_with_no_entry_that_may_decide_sends_nothing(self):
        self.recorded(model=review_verdict.run_model(DEEPSEEK_ENTRY))
        self.style()
        self.pick({"show": "dcfs-reviewer:\n  1. %s [paid] available\n"
                   % DEEPSEEK_ENTRY})

        code, out, err = self.send()

        self.assertEqual((code, self.spawned), (1, []))
        self.assertIn(
            "SEND %s: not sent: no entry of the chain of %s is of a model "
            "that may decide alone" % (REVIEWER, REVIEWER), err)
        # No seat was sent, so the label is free for the round that is.
        self.assertFalse(os.path.exists(
            os.path.join(self.repo, ".review", "r1")))

    def test_an_opus_nits_fixed_of_such_a_merge_does_not_decide(self):
        # one-review-bar.md: a NITS-FIXED counts as the MERGE it
        # reviewed, never as a verdict of its own model.
        self.style(commit_id=self.first)
        self.recorded(commit_id=self.first,
                      model=review_verdict.run_model(DEEPSEEK_ENTRY))
        self.style()
        self.recorded("--reviewed", self.first, model=OPUS,
                      verdict="NITS-FIXED")

        (code, out, err), _ = self.decider_round()

        self.assertEqual((code, err), (0, ""))
        self.assertEqual(
            [argv[argv.index("--entry") + 1] for argv, _ in self.spawned],
            [API_OPUS_ENTRY])

    def test_a_label_that_is_no_file_name_is_refused(self):
        # ".." would name the checkout itself as the round's folder.
        for label in ("..", ".", "", "-x", "a/b"):
            code, out, err = self.send("--label=" + label)

            self.assertEqual((code, out, self.spawned), (1, "", []), label)
            self.assertIn("is no name of a round", err, label)
            self.assertFalse(os.path.exists(
                os.path.join(self.repo, ".review")), label)

    def test_a_round_interrupted_while_exported_leaves_its_label_free(self):
        def interrupted(repo, folder, *rest):
            os.makedirs(folder)
            raise KeyboardInterrupt

        with mock.patch.object(review_verdict, "export_round", interrupted):
            with self.assertRaises(KeyboardInterrupt):
                self.send()

        self.assertFalse(os.path.exists(
            os.path.join(self.repo, ".review", "r1")))

    def test_a_seat_that_cannot_start_leaves_no_run_behind(self):
        def refused(argv, **kwargs):
            raise OSError("no more processes")

        self.spawn = refused

        code, out, err = self.send()

        self.assertEqual(code, 1)
        self.assertIn("not sent: no more processes", err)
        for role in (REVIEWER, STYLE):
            self.assertFalse(os.path.exists(
                os.path.join(self.runs, "r1-" + role)), role)
        self.assertFalse(os.path.exists(
            os.path.join(self.repo, ".review", "r1")))

    def test_an_interrupt_before_a_seat_starts_frees_the_label(self):
        def interrupted(argv, **kwargs):
            raise KeyboardInterrupt

        self.spawn = interrupted

        with self.assertRaises(KeyboardInterrupt):
            self.send()

        self.assertFalse(os.path.exists(
            os.path.join(self.repo, ".review", "r1")))

    def test_the_deciding_reviews_are_the_chains_deciding_roles(self):
        # review_verdict.py writes the list out so that land.py, which
        # loads it, does not load model_chain.py.
        self.assertEqual(
            review_verdict.DECIDING_REVIEWS,
            tuple(role for role in review_verdict.ROLES
                  if role in model_chain.DECIDING_ROLES))

    def test_only_a_deciding_seat_is_briefed_as_a_deciding_review(self):
        # seat_command runs the fact checker without --deciding-review.
        def brief(role):
            return review_verdict.seat_brief(
                role, "/folder", "step", self.second, self.first, "main",
                None, None)

        self.assertIn("a deciding review", brief(REVIEWER))
        self.assertIn("a deciding review", brief(STYLE))
        self.assertNotIn("deciding review", brief(FACT_CHECKER))

    def test_a_later_round_gets_the_difference_from_the_commit_it_read(self):
        self.recorded(commit_id=self.first, verdict="FIX")
        self.style(commit_id=self.first)

        code, out, err = self.send()

        self.assertEqual((code, err), (0, ""))
        name = "delta-%s.diff" % REVIEWER
        self.assertEqual(self.export(name),
                         git(self.repo, "diff", self.first, self.second)
                         + "\n")
        with open(os.path.join(self.runs, "r1-" + REVIEWER,
                               review_verdict.BRIEF_FILE),
                  encoding="utf-8") as f:
            self.assertIn(name, f.read())

    def test_send_sends_nothing_to_a_seat_that_is_held_or_done(self):
        # The style seat said MERGE on the first commit: it is held while
        # the correctness seat has yet to read anything.
        self.style(commit_id=self.first)

        code, out, err = self.send()

        self.assertEqual((code, err), (0, ""))
        self.assertEqual(
            out.splitlines(),
            ["SEND %s: sent to %s, run %s" % (
                REVIEWER, DEEPSEEK_ENTRY,
                os.path.join(self.runs, "r1-" + REVIEWER)),
             "HOLD %s: MERGE on %s, waits for %s" % (
                 STYLE, self.first[:12], REVIEWER)])
        self.assertEqual([argv[argv.index("--role") + 1]
                          for argv, _ in self.spawned], [REVIEWER])

    def test_send_with_every_seat_done_sends_nothing_and_says_so(self):
        self.recorded()
        self.style()

        code, out, err = self.send()

        self.assertEqual((code, err), (0, ""))
        self.assertEqual(out.splitlines(),
                         ["DONE " + REVIEWER, "DONE " + STYLE, "MAY MERGE"])
        self.assertEqual(self.spawned, [])
        self.assertFalse(os.path.exists(os.path.join(self.repo, ".review")))

    def test_a_label_that_was_used_is_refused_and_nothing_is_sent(self):
        self.assertEqual(self.send()[0], 0)
        self.spawned = []

        code, out, err = self.send()

        self.assertEqual((code, out), (1, ""))
        self.assertIn("label r1 was used", err)
        self.assertEqual(self.spawned, [])

    def test_a_seat_whose_chain_gives_no_model_is_not_sent(self):
        self.pick({STYLE: KIMI_ENTRY})

        code, out, err = self.send()

        self.assertEqual(code, 1)
        self.assertEqual(out.splitlines(), [
            "SEND %s: sent to %s, run %s" % (
                STYLE, KIMI_ENTRY, os.path.join(self.runs, "r1-" + STYLE))])
        self.assertIn("SEND %s: not sent: no model: role %s: every model is "
                      "exhausted" % (REVIEWER, REVIEWER), err)
        self.assertEqual([argv[argv.index("--role") + 1]
                          for argv, _ in self.spawned], [STYLE])

    def test_send_of_a_tree_with_changes_not_committed_is_refused(self):
        # A seat reads the commit; its record is of the lane's tree.
        write(os.path.join(self.repo, "file"), "edited\n")

        code, out, err = self.send()

        self.assertEqual((code, out), (1, ""))
        self.assertIn("has changes that are not committed", err)
        self.assertEqual(self.spawned, [])

    def test_a_seat_notes_its_run_reviews_and_records_the_verdict(self):
        code, out, err, run = self.seat()

        self.assertEqual((code, err), (0, ""))
        (argv,) = self.foreman_calls()
        self.assertEqual(argv, [
            "--single", "--read-only", "--no-defer", "--detached-run",
            "--deciding-review", "--backend", "opencode",
            "--model", DEEPSEEK_ENTRY, "--out", run, "r1-seat", self.repo,
            os.path.join(run, review_verdict.BRIEF_FILE)])
        entry = self.read_entry()
        self.assertEqual(
            (entry["verdict"], entry["model"], entry["commit"],
             entry["round"]),
            ("FIX", "opencode-go-deepseek-v4-pro", self.second, 1))

    def test_a_seat_passes_the_wake_command_on_to_foreman(self):
        self.commands += ["--wake-cmd", "true"]

        self.assertEqual(self.seat()[0], 0)

        (argv,) = self.foreman_calls()
        self.assertEqual(argv[argv.index("--wake-cmd") + 1], "true")

    def test_the_binary_carries_the_scripts_a_round_runs(self):
        # `bazel run //tools/agents:review_verdict -- send` runs from the
        # binary's runfiles, where only what the target declares is.
        for script in ("model_chain.py", "admission.py", "foreman.py"):
            path = shlex.split(review_verdict.beside(script))[-1]
            self.assertTrue(os.path.exists(path), script)

    def test_a_fact_check_seat_is_no_deciding_review(self):
        # foreman.py refuses --deciding-review for a model of no
        # reviewer chain, and the fact checker's chain is none.
        code, out, err, run = self.seat(role=FACT_CHECKER, entry=KIMI_ENTRY)

        self.assertEqual((code, err), (0, ""))
        (argv,) = self.foreman_calls()
        self.assertEqual(argv, [
            "--single", "--read-only", "--no-defer", "--detached-run",
            "--backend", "opencode", "--model", KIMI_ENTRY,
            "--role", FACT_CHECKER, "--out", run, "r1-seat", self.repo,
            os.path.join(run, review_verdict.BRIEF_FILE)])

    def test_a_review_that_fails_records_nothing(self):
        code, out, err, run = self.seat(FAKE_STATUS="2")

        self.assertEqual(code, 2)
        self.assertIn("foreman.py exited 2: no verdict is recorded", err)
        self.assertEqual(
            review_verdict.read_entries(self.dashboard, self.tree), [])

    def test_a_held_seat_starts_no_review(self):
        # A MERGE on the first commit is held while the correctness seat
        # has read nothing. (A MERGE on the tip would be DONE, which
        # note-run does not refuse.)
        self.style(commit_id=self.first)

        code, out, err, run = self.seat(role=STYLE, entry=KIMI_ENTRY)

        self.assertEqual(code, 1)
        self.assertIn("is held until", err)
        self.assertEqual(self.foreman_calls(), [])

    def test_a_tree_that_moved_under_the_review_is_not_recorded(self):
        moved = FAKE_FOREMAN.replace(
            "sys.exit(", "import subprocess\n"
            "subprocess.run(['git', 'commit', '-q', '--allow-empty', '-m',"
            " '1.2: moved'], check=True, cwd=sys.argv[-2])\n"
            "with open(os.path.join(sys.argv[-2], 'file'), 'w',"
            " encoding='utf-8') as f:\n    f.write('3')\n"
            "subprocess.run(['git', 'commit', '-qam', '1.2: third'],"
            " check=True, cwd=sys.argv[-2])\nsys.exit(")
        write(os.path.join(self.tmp, "foreman.py"), moved)

        code, out, err, run = self.seat()

        self.assertEqual(code, 1)
        self.assertIn("the tree moved while the run read it", err)
        self.assertEqual(
            review_verdict.read_entries(self.dashboard, self.tree), [])

    def test_a_seat_whose_lane_left_its_commit_reviews_nothing(self):
        # `send` exported the first commit; the author has committed since.
        # A review of those exports would be recorded for a tree the seat
        # did not read, so none starts.
        code, out, err, run = self.seat(commit_id=self.first)

        self.assertEqual(code, 1)
        self.assertIn("is no longer at %s" % self.first, err)
        self.assertEqual(self.foreman_calls(), [])
        self.assertFalse(os.path.exists(
            os.path.join(run, review_verdict.RUN_NOTE)))

    def test_a_tip_that_cannot_be_exported_sends_nothing_and_keeps_the_label(
            self):
        # tarfile's "data" filter refuses a link that leaves the folder
        # (https://docs.python.org/3/library/tarfile.html#tarfile.data_filter).
        os.symlink("/etc/hostname", os.path.join(self.repo, "link"))
        git(self.repo, "add", "link")
        git(self.repo, "commit", "-q", "-m", "1.2: a link out of the tree")

        code, out, err = self.send()

        self.assertEqual((code, out), (1, ""))
        self.assertIn("cannot be exported", err)
        self.assertEqual(self.spawned, [])
        self.assertFalse(os.path.exists(
            os.path.join(self.repo, ".review", "r1")))

    def test_a_relative_out_is_the_senders_not_the_lanes(self):
        # The seat runs with the lane as its directory: a relative folder
        # would be another one there.
        self.addCleanup(os.chdir, os.getcwd())
        os.chdir(self.tmp)
        self.runs = "relative-runs"

        self.assertEqual(self.send()[0], 0)

        run = os.path.join(self.tmp, "relative-runs", "r1-" + REVIEWER)
        (argv, _), _ = self.spawned
        self.assertEqual(argv[argv.index("--run") + 1], run)
        self.assertTrue(os.path.isfile(
            os.path.join(run, review_verdict.BRIEF_FILE)))

    def test_under_bazel_run_relative_paths_are_the_callers(self):
        # `bazel run` starts the tool in its runfiles and names the
        # caller's directory in BUILD_WORKING_DIRECTORY
        # (bazel.build/docs/user-manual, "run").
        self.environ["BUILD_WORKING_DIRECTORY"] = self.tmp
        self.runs = "relative-runs"
        write(os.path.join(self.tmp, "answers.md"), "Finding 1 is declined.")
        self.recorded(verdict="FIX")
        self.style()
        out, err = io.StringIO(), io.StringIO()

        code = review_verdict.main(
            ["send", "--repo", os.path.relpath(self.repo, self.tmp),
             "--main", "main", "--label", "r1", "--out", self.runs,
             "--answers", "answers.md", *self.commands],
            environ=self.environ, stdout=out, stderr=err,
            now=lambda: self.now, spawn=self.spawn)

        self.assertEqual((code, err.getvalue()), (0, ""))
        run = os.path.join(self.tmp, "relative-runs", "r1-" + REVIEWER)
        ((argv, _),) = self.spawned
        self.assertEqual(argv[argv.index("--run") + 1], run)
        with open(os.path.join(run, review_verdict.BRIEF_FILE),
                  encoding="utf-8") as f:
            self.assertIn("Finding 1 is declined.", f.read())


if __name__ == "__main__":
    unittest.main()
