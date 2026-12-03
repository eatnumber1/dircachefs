# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests for cost_model data: what each role and model costs and delivers.

The fixture is testdata/cost_model/. Its Claude week resets
2026-10-30T08:00Z and every ledger row of the Claude plan falls in the week
that ends 2026-10-23T08:00Z, where the meter peaked at 40% over 2,000,000
tokens: 20% per million. Its Gemini week resets 2026-10-24T03:07:32Z and
peaked at 30% over 2,000,000 tokens: 15% per million. Every figure below is
worked out from those by hand.
"""

import copy
import datetime
import io
import json
import os
import shutil
import tempfile
import unittest
from unittest import mock

import cost_data
import cost_model
import dashboard
import dashboard_base as base
import model_chain
import pick_cost
import pool_price
import quota_share
import review_findings

TESTDATA = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                        "testdata", "cost_model")
CLAUDE_RESETS = "2026-10-30T08:00:00Z"
GEMINI_RESETS = "2026-10-24T03:07:32Z"
STEPS_MERGED = {"25.1", "25.2"}


def read(*parts):
    with open(os.path.join(TESTDATA, *parts), encoding="utf-8") as f:
        return f.read()


def fixture_runs():
    return {name: json.loads(read("runs", name, "tokens.json"))
            for name in os.listdir(os.path.join(TESTDATA, "runs"))}


def fixture_readings():
    readings = {pool: (None, []) for pool in quota_share.POOLS}
    readings[quota_share.CLAUDE_WEEK] = (
        CLAUDE_RESETS, [{"when": r["when"], "actual": r["actual"]}
                        for r in json.loads(read("budget.json"))])
    readings[quota_share.GEMINI_WEEK] = (
        GEMINI_RESETS, [{"when": "2026-10-21T00:00:00Z", "actual": 30}])
    return readings


def fixture_findings():
    with tempfile.TemporaryDirectory() as root:
        shutil.copytree(os.path.join(TESTDATA, "review-findings"),
                        os.path.join(root, "docs", "plan", "review-findings"))
        return base.parse_findings(review_findings.ledger_text(root))


def build(**kwargs):
    args = dict(
        ledger=base.parse_ledger(read("dispatch-ledger.tsv")),
        findings=fixture_findings(),
        runs=fixture_runs(), readings=fixture_readings(),
        merged=STEPS_MERGED)
    args.update(kwargs)
    return cost_data.build(**args)


def cell(data, role, model):
    found = [c for c in data["cells"]
             if c["role"] == role and c["model"] == model]
    assert len(found) == 1, (role, model, [
        (c["role"], c["model"]) for c in data["cells"]])
    return found[0]


class RolesAndModelsTest(unittest.TestCase):

    def test_a_foreman_run_is_split_into_its_sessions_by_role(self):
        data = build()
        # Run 25.1: worker 600,000 tokens, review 200,000, fix 200,000.
        fix = cell(data, "fix", "claude-sonnet-5-5")
        self.assertEqual(fix["jobs"], 1)
        self.assertEqual(fix["tokens"], {
            "total": 200000, "input": 10, "output": 1990,
            "cache_read": 150000, "cache_creation": 48000})
        review = cell(data, "review", "claude-sonnet-5-5")
        self.assertEqual(review["jobs"], 1)
        self.assertEqual(review["tokens"]["total"], 200000)

    def test_a_session_that_reports_no_cache_creation_has_none_not_zero(self):
        survey = cell(build(), "survey", "gemini-3.8-flash")
        self.assertIsNone(survey["tokens"]["cache_creation"])
        self.assertEqual(survey["tokens"]["total"], 1000000)

    def test_the_answering_model_counts_not_the_requested_alias(self):
        data = build()
        # Run 25.1's review asked for haiku and sonnet answered.
        self.assertEqual(cell(data, "review", "claude-sonnet-5-5")["jobs"], 1)
        self.assertTrue(cell(data, "review", "claude-sonnet-5-5")["answered"])
        # A ledger row that records only the alias is listed under it and
        # says the answering model is not known.
        alias = cell(data, "worker", "haiku")
        self.assertFalse(alias["answered"])
        self.assertEqual(alias["jobs"], 1)

    def test_an_agy_session_is_named_without_its_effort_suffix(self):
        data = build()
        survey = cell(data, "survey", "gemini-3.8-flash")
        self.assertEqual(survey["jobs"], 1)
        self.assertEqual(survey["tokens"]["total"], 1000000)

    def test_a_ledger_row_is_a_role_by_its_task_class(self):
        data = build()
        roles = {(c["role"], c["model"]) for c in data["cells"]}
        self.assertIn(("worker", "claude-sonnet-5-5"), roles)
        self.assertIn(("review", "claude-haiku-5-5"), roles)
        self.assertIn(("clerk", "claude-haiku-5-5"), roles)
        self.assertIn(("review", "gemini-4-argon"), roles)

    def test_a_foreman_row_without_a_run_is_one_job_by_its_mode(self):
        data = build(runs={})
        survey = cell(data, "survey", "gemini-3.8-flash")
        self.assertEqual(survey["jobs"], 1)
        self.assertEqual(survey["tokens"]["total"], 1000000)
        self.assertEqual(survey["tokens"]["input"], 400000)
        # The run 25.1 is a single worker job of the row's whole 1,000,000.
        worker = cell(data, "worker", "claude-sonnet-5-5")
        self.assertEqual(worker["tokens"]["total"], 1000000 + 600000
                         + 400000 + 100000)
        # The row's notes record the run's list price.
        self.assertAlmostEqual(worker["list_usd"], 2.0)

    def test_a_run_whose_tokens_differ_from_its_row_is_not_split(self):
        runs = fixture_runs()
        runs["25.1"]["sessions"][0]["usage"]["total_tokens"] += 1
        data = build(runs=runs)
        self.assertEqual(cell(data, "worker", "claude-sonnet-5-5")["jobs"], 4)
        self.assertEqual(
            [c for c in data["cells"] if c["role"] == "fix"], [])
        self.assertTrue(any("25.1" in note and "tokens" in note
                            for note in data["notes"]))


class QuotaTest(unittest.TestCase):

    def test_the_percent_of_a_week_is_quota_shares_conversion(self):
        data = build()
        week = {w["index"]: w for w in data["rates"][quota_share.CLAUDE_WEEK]}
        self.assertEqual(week[1]["pct_per_mtok"], 20.0)
        # The 2026-10-05 row's week has no reading.
        self.assertIsNone(week[3]["pct_per_mtok"])
        fix = cell(data, "fix", "claude-sonnet-5-5")
        self.assertAlmostEqual(
            fix["pools"][quota_share.CLAUDE_WEEK]["pct"], 4.0)
        survey = cell(data, "survey", "gemini-3.8-flash")
        self.assertAlmostEqual(
            survey["pools"][quota_share.GEMINI_WEEK]["pct"], 15.0)

    def test_a_job_in_a_week_without_a_reading_is_unmeasured_not_zero(self):
        data = build()
        worker = cell(data, "worker", "claude-sonnet-5-5")
        claude = worker["pools"][quota_share.CLAUDE_WEEK]
        # 600,000 + 600,000 converted (12% each); the 2026-10-05 row did not.
        self.assertAlmostEqual(claude["pct"], 24.0)
        self.assertEqual(claude["jobs"], 3)
        self.assertEqual(claude["unconverted"], 1)

    def test_with_no_reading_every_percent_is_none(self):
        readings = {pool: (None, []) for pool in quota_share.POOLS}
        data = build(readings=readings)
        for c in data["cells"]:
            for name, pool in c["pools"].items():
                self.assertIsNone(pool["pct"], (c["role"], c["model"], name))

    def test_the_cost_of_a_pool_with_no_weekly_meter_is_not_a_percent(self):
        data = build()
        clerk = cell(data, "clerk", "claude-haiku-5-5")
        self.assertEqual(list(clerk["pools"]), ["paid:anthropic"])
        self.assertIsNone(clerk["pools"]["paid:anthropic"]["pct"])


class DollarsTest(unittest.TestCase):

    def test_a_paid_row_has_the_dollars_its_notes_record(self):
        data = build()
        self.assertEqual(
            cell(data, "clerk", "claude-haiku-5-5")["usd"],
            {"total": 0.05, "unmeasured": 0})
        argon = cell(data, "review", "gemini-4-argon")
        self.assertEqual(argon["usd"], {"total": 1.2, "unmeasured": 0})
        self.assertEqual(list(argon["pools"]), ["paid:google"])

    def test_a_paid_row_without_a_cost_is_unmeasured_not_free(self):
        data = build()
        worker = cell(data, "worker", "claude-sonnet-5-5")
        self.assertEqual(worker["usd"], {"total": None, "unmeasured": 1})

    def test_a_plan_row_has_no_dollars(self):
        self.assertIsNone(cell(build(), "survey", "gemini-3.8-flash")["usd"])

    def test_a_claude_session_reports_its_list_price(self):
        data = build()
        self.assertAlmostEqual(
            cell(data, "worker", "claude-sonnet-5-5")["list_usd"], 1.5)
        self.assertAlmostEqual(
            cell(data, "fix", "claude-sonnet-5-5")["list_usd"], 0.25)
        self.assertIsNone(cell(data, "worker", "haiku")["list_usd"])


class OutcomesTest(unittest.TestCase):

    def test_a_worker_is_merged_or_not_with_its_fix_rounds(self):
        outcomes = cell(build(), "worker", "claude-sonnet-5-5")["outcomes"]
        # Run 25.1's worker and row b are of merged steps; the paid row (25.4)
        # and the 2026-10-05 row (25.0) are of steps this test does not merge.
        self.assertEqual(outcomes["merged"], 2)
        self.assertEqual(outcomes["not_merged"], 2)
        # Rounds 1 (run 25.1), 2 (row b) and 1 (row i); the other row
        # recorded none.
        self.assertEqual(outcomes["fix_rounds"], 4)
        self.assertEqual(outcomes["fix_rounds_unmeasured"], 1)

    def test_a_delegated_job_belongs_to_the_step_that_delegated_it(self):
        outcomes = cell(build(), "worker", "gemini-3.8-flash")["outcomes"]
        self.assertEqual(outcomes["merged"], 1)
        self.assertEqual(outcomes["fix_rounds"], 0)

    def test_no_recorded_rounds_leave_the_fix_rounds_unmeasured(self):
        outcomes = cell(build(), "worker", "haiku")["outcomes"]
        self.assertEqual(outcomes["merged"], 0)
        self.assertEqual(outcomes["not_merged"], 1)
        self.assertIsNone(outcomes["fix_rounds"])

    def test_a_reviewer_has_findings_by_severity_and_those_later_fixed(self):
        outcomes = cell(build(), "review", "claude-haiku-5-5")["outcomes"]
        self.assertEqual(outcomes["findings"],
                         {"blocker": 1, "should": 1, "nit": 1})
        self.assertEqual(outcomes["fixed"], {"blocker": 1, "should": 1})

    def test_a_finding_is_the_reviewers_by_the_model_in_its_name(self):
        data = build()
        self.assertEqual(
            cell(data, "review", "claude-sonnet-5-5")["outcomes"]["findings"],
            {"should": 1})
        argon = cell(data, "review", "gemini-4-argon")["outcomes"]
        # A clean review (severity none) is no finding; a rejected one is
        # found but not fixed.
        self.assertEqual(argon["findings"], {"blocker": 1})
        self.assertEqual(argon["fixed"], {})

    def test_a_reviewer_known_only_by_alias_is_listed_under_it(self):
        sonnet = cell(build(), "review", "sonnet")
        self.assertEqual(sonnet["jobs"], 0)
        self.assertEqual(sonnet["outcomes"]["findings"], {"nit": 1})

    def test_a_remark_is_listed_beside_the_findings(self):
        # A remark does not block, and the ledger records it as one (F903).
        text = cost_data.outcomes_text(
            {"findings": {"blocker": 1, "remark": 2}, "fixed": {"blocker": 1}})
        self.assertIn("remark 2", text)


class WindowTest(unittest.TestCase):

    def test_a_window_keeps_the_jobs_and_findings_inside_it(self):
        data = build(since="2026-10-10")
        self.assertEqual(
            cell(data, "worker", "claude-sonnet-5-5")["jobs"], 3)
        self.assertNotIn(("review", "sonnet"),
                         [(c["role"], c["model"]) for c in data["cells"]])

    def test_until_is_exclusive(self):
        data = build(until="2026-10-19")
        self.assertEqual(cell(data, "worker", "claude-sonnet-5-5")["jobs"], 3)
        self.assertNotIn(("clerk", "claude-haiku-5-5"),
                         [(c["role"], c["model"]) for c in data["cells"]])

    def test_the_week_is_shared_among_every_row_whatever_the_window(self):
        data = build(since="2026-10-18T11:30:00Z", until="2026-10-18T12:30:00Z")
        review = cell(data, "review", "claude-haiku-5-5")
        # Only row c is in the window, but the week's 20% per million still
        # divides the meter's 40% among all 2,000,000 tokens.
        self.assertAlmostEqual(
            review["pools"][quota_share.CLAUDE_WEEK]["pct"], 4.0)
        self.assertEqual(data["window"], {
            "since": "2026-10-18T11:30:00Z", "until": "2026-10-18T12:30:00Z"})


class PerMergedStepTest(unittest.TestCase):

    def test_each_pools_draw_per_merged_step(self):
        per = build(since="2026-10-10")["per_merged_step"]
        self.assertEqual(per["steps"], ["25.1", "25.2"])
        claude = per["pools"][quota_share.CLAUDE_WEEK]
        # 25.1: 12 + 4 + 4; 25.2: 12 + 4.
        self.assertAlmostEqual(claude["total"], 36.0)
        self.assertEqual((claude["drew"], claude["unmeasured"]), (2, 0))
        self.assertAlmostEqual(claude["per_merged_step"], 18.0)
        gemini = per["pools"][quota_share.GEMINI_WEEK]
        self.assertAlmostEqual(gemini["total"], 30.0)
        self.assertAlmostEqual(gemini["per_merged_step"], 15.0)

    def test_a_step_that_did_not_draw_a_pool_counts_as_zero_in_its_mean(self):
        google = build(since="2026-10-10")["per_merged_step"]["pools"][
            "paid:google"]
        self.assertEqual(google["unit"], "usd")
        self.assertAlmostEqual(google["total"], 1.2)
        self.assertEqual(google["drew"], 1)
        self.assertAlmostEqual(google["per_merged_step"], 0.6)
        self.assertAlmostEqual(google["per_drawing_step"], 1.2)

    def test_a_step_with_an_unconverted_job_is_left_out_not_counted_as_zero(
            self):
        per = build(merged=STEPS_MERGED | {"25.0"})["per_merged_step"]
        claude = per["pools"][quota_share.CLAUDE_WEEK]
        self.assertEqual(per["count"], 3)
        self.assertEqual(claude["unmeasured"], 1)
        self.assertAlmostEqual(claude["total"], 36.0)
        # 36 over the two steps that were measured, not over three.
        self.assertAlmostEqual(claude["per_merged_step"], 18.0)

    def spanning(self, early_tokens):
        """A merged step whose worker ran before the window, its review in
        it, and a merged step wholly before the window."""
        ledger = [
            ledger_row(id="w", step="25.1", agent="dcfs-implementer",
                       task_class="implementation", model="claude-sonnet-5-5",
                       dispatched="2026-10-18T10:00:00Z",
                       tokens=early_tokens),
            ledger_row(id="r", step="25.1", agent="dcfs-reviewer",
                       task_class="review", model="claude-sonnet-5-5",
                       dispatched="2026-10-19T11:00:00Z", tokens="1000000"),
            ledger_row(id="o", step="25.2", agent="dcfs-implementer",
                       task_class="implementation", model="claude-sonnet-5-5",
                       dispatched="2026-10-17T10:00:00Z", tokens="")]
        return build(ledger=ledger, findings=[], runs={},
                     since="2026-10-19")["per_merged_step"]

    def test_a_step_that_began_before_the_window_keeps_its_earlier_jobs(self):
        per = self.spanning("1000000")
        claude = per["pools"][quota_share.CLAUDE_WEEK]
        # 2,000,000 tokens of the week moved the meter to 40%: 20% per
        # million, so the step's two jobs draw 40%, not the review's 20%.
        self.assertEqual((per["count"], per["steps"]), (1, ["25.1"]))
        self.assertAlmostEqual(claude["total"], 40.0)

    def test_a_job_after_the_window_is_not_counted_with_its_step(self):
        def job(id, when):
            return ledger_row(
                id=id, step="25.1", agent="dcfs-implementer",
                task_class="implementation", model="claude-sonnet-5-5",
                dispatched=when, tokens="1000000")

        per = build(
            ledger=[job("w", "2026-10-18T10:00:00Z"),
                    job("r", "2026-10-19T11:00:00Z"),
                    job("late", "2026-10-22T10:00:00Z")],
            findings=[], runs={}, since="2026-10-19",
            until="2026-10-21")["per_merged_step"]
        # 3,000,000 tokens of the week moved the meter to 40%: 13.33% per
        # million; the step's two jobs before the window's end draw 26.67%.
        self.assertAlmostEqual(
            per["pools"][quota_share.CLAUDE_WEEK]["total"], 80 / 3)

    def test_an_earlier_job_without_a_figure_leaves_the_step_unmeasured(self):
        claude = self.spanning("")["pools"][quota_share.CLAUDE_WEEK]
        self.assertEqual((claude["drew"], claude["unmeasured"]), (1, 1))
        self.assertIsNone(claude["total"])

    def test_a_pool_no_merged_step_drew_has_no_mean(self):
        pools = build(since="2026-10-10")["per_merged_step"]["pools"]
        self.assertNotIn("paid:anthropic", pools)


class TextTest(unittest.TestCase):

    def test_the_table_has_a_row_per_role_and_model(self):
        text = cost_data.render_text(build(since="2026-10-10"))
        lines = text.splitlines()
        header = next(line for line in lines if line.startswith("Role"))
        for column in ("Model", "Jobs", "Tokens", "% of week", "$ paid",
                       "Outcomes"):
            self.assertIn(column, header)
        fix = next(line for line in lines
                   if line.startswith("fix") and "claude-sonnet-5-5" in line)
        self.assertIn("Claude week 4.0", fix)
        self.assertIn("10/1990/198000", fix)

    def test_unmeasured_is_said_in_words(self):
        text = cost_data.render_text(build())
        clerk = next(line for line in text.splitlines()
                     if line.startswith("clerk"))
        self.assertIn("0.05", clerk)
        worker = next(line for line in text.splitlines()
                      if line.startswith("worker")
                      and "claude-sonnet-5-5" in line)
        self.assertIn("unmeasured", worker)

    def test_the_tokens_say_how_many_jobs_are_left_out_of_them(self):
        self.assertEqual(
            cost_data.tokens_text(
                {"total": 100, "input": 10, "output": 20, "cache_read": 60,
                 "cache_creation": None},
                {"tokens": 2, "breakdown": 1}),
            "100 (10/20/60) (+2 unmeasured) (+1 without a breakdown)")
        self.assertEqual(
            cost_data.tokens_text(
                {"total": 100, "input": None, "output": None,
                 "cache_read": None, "cache_creation": None},
                {"tokens": 1, "breakdown": 3}),
            "100 (unmeasured) (+1 unmeasured)")

    def test_the_table_says_it_for_a_cell_summing_jobs_with_gaps(self):
        # Two of the four sonnet workers have no token breakdown.
        text = cost_data.render_text(build())
        worker = next(line for line in text.splitlines()
                      if line.startswith("worker")
                      and "claude-sonnet-5-5" in line)
        self.assertIn("1700000 (300/29800/1169900) (+2 without a breakdown)",
                      worker)

    def test_an_alias_row_says_the_model_is_only_requested(self):
        text = cost_data.render_text(build())
        alias = next(line for line in text.splitlines()
                     if line.startswith("worker") and "haiku" in line
                     and "claude-haiku" not in line)
        self.assertIn("(alias)", alias)


class CommandTest(unittest.TestCase):

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.home = tmp.name
        self.root = os.path.join(tmp.name, "repo")
        plan = os.path.join(self.root, "docs", "plan")
        os.makedirs(plan)
        shutil.copytree(os.path.join(TESTDATA, "review-findings"),
                        os.path.join(plan, "review-findings"))
        shutil.copytree(os.path.join(TESTDATA, "runs"), os.path.join(
            self.home, ".cache", "dcfs", "foreman-runs"))
        self.dash = os.path.join(self.home, "dash")
        os.makedirs(self.dash)
        for name in ("budget.json", "pools_history.json"):
            shutil.copy(os.path.join(TESTDATA, name), self.dash)
        shutil.copy(os.path.join(TESTDATA, "dispatch-ledger.tsv"),
                    os.path.join(self.dash, "dispatch_ledger.tsv"))
        self.environ = {"HOME": self.home, "DCFS_DASHBOARD_DIR": self.dash}

    def run_main(self, *argv):
        out, err = io.StringIO(), io.StringIO()
        code = cost_model.main(["data", "--root", self.root, *argv],
                               stdout=out, stderr=err, environ=self.environ)
        return code, out.getvalue(), err.getvalue()

    def test_a_checkout_without_reviews_costs_with_no_findings(self):
        shutil.rmtree(os.path.join(
            self.root, "docs", "plan", "review-findings"))

        code, out, err = self.run_main("--json", "--since", "2026-10-10")

        self.assertEqual(code, 0, err)
        self.assertIn("review findings", " ".join(json.loads(out)["notes"]))

    def test_the_command_reads_the_ledger_the_runs_and_the_meters(self):
        code, out, err = self.run_main("--json", "--since", "2026-10-10")
        self.assertEqual((code, err), (0, ""))
        data = json.loads(out)
        fix = cell(data, "fix", "claude-sonnet-5-5")
        self.assertAlmostEqual(
            fix["pools"][quota_share.CLAUDE_WEEK]["pct"], 4.0)
        # The ledger's merged verdicts decide which steps are merged.
        self.assertEqual(data["per_merged_step"]["steps"], ["25.1", "25.2"])

    def test_the_default_output_is_the_text_table(self):
        code, out, _ = self.run_main()
        self.assertEqual(code, 0)
        self.assertTrue(any(line.startswith("Role")
                            for line in out.splitlines()))

    def test_a_window_that_is_not_a_time_is_a_usage_error(self):
        code, out, err = self.run_main("--since", "last tuesday")
        self.assertEqual(code, 2)
        self.assertIn("--since", err)
        self.assertEqual(out, "")

    def test_a_ledger_that_cannot_be_read_is_said(self):
        os.remove(os.path.join(self.dash, "dispatch_ledger.tsv"))
        code, out, err = self.run_main()
        self.assertEqual(code, 2)
        self.assertIn("dispatch_ledger.tsv", err)
        self.assertIn("no ledger at", err)

    def test_a_ledger_that_is_not_a_file_says_it_cannot_be_read(self):
        # A directory where the file belongs: IsADirectoryError, no
        # FileNotFoundError.
        path = os.path.join(self.dash, "dispatch_ledger.tsv")
        os.remove(path)
        os.makedirs(path)
        code, out, err = self.run_main()
        self.assertEqual(code, 2)
        self.assertIn("cannot read the ledger at %s: Is a directory" % path,
                      err)

    def test_an_unreadable_run_is_a_note_not_a_missing_figure(self):
        path = os.path.join(self.home, ".cache", "dcfs", "foreman-runs",
                            "25.1", "tokens.json")
        with open(path, "w", encoding="utf-8") as f:
            f.write("{")
        code, out, err = self.run_main("--json")
        self.assertEqual(code, 0)
        self.assertTrue(any("25.1" in note
                            for note in json.loads(out)["notes"]))

    def test_an_unknown_flag_is_a_usage_error(self):
        out, err = io.StringIO(), io.StringIO()
        code = cost_model.main(["data", "--bogus"], stdout=out, stderr=err,
                               environ=self.environ)
        self.assertEqual(code, 2)
        self.assertEqual(out.getvalue(), "")

    def test_malformed_ledger_lines_are_skipped_and_said(self):
        path = os.path.join(self.dash, "dispatch_ledger.tsv")
        with open(path, "a", encoding="utf-8") as f:
            f.write("only\ttwo fields\n")
        code, out, _ = self.run_main("--json")
        self.assertEqual(code, 0)
        self.assertTrue(any("2 fields" in note
                            for note in json.loads(out)["notes"]))

    def test_an_unreadable_meter_file_is_said_and_the_rest_still_convert(
            self):
        with open(os.path.join(self.dash, "quota.json"), "w",
                  encoding="utf-8") as f:
            f.write("{")
        code, out, _ = self.run_main("--json", "--since", "2026-10-10")
        self.assertEqual(code, 0)
        data = json.loads(out)
        self.assertTrue(any("meter readings" in note
                            and "could not be read" in note
                            for note in data["notes"]))
        # budget.json and the history of pools do not depend on quota.json.
        fix = cell(data, "fix", "claude-sonnet-5-5")
        self.assertAlmostEqual(
            fix["pools"][quota_share.CLAUDE_WEEK]["pct"], 4.0)


LEDGER_COLUMNS = (
    "id dispatched step task_class agent model effort tokens duration_s "
    "rounds blockers shoulds nits escapes verdict notes input_tokens "
    "output_tokens cache_read_tokens cache_creation_tokens").split()


def ledger_row(**fields):
    """A ledger row with every column, empty unless given."""
    row = dict.fromkeys(LEDGER_COLUMNS, "")
    row.update(dispatched="2026-10-18T10:00:00Z", tokens="1000")
    row.update(fields)
    return row


class EdgesTest(unittest.TestCase):

    def roles(self, *rows):
        data = build(ledger=list(rows), findings=[], runs={})
        return {(c["role"], c["model"]) for c in data["cells"]}

    def test_a_row_with_no_task_class_is_a_role_by_its_agent(self):
        self.assertEqual(self.roles(
            ledger_row(id="1", agent="Explore", model="haiku"),
            ledger_row(id="2", agent="dcfs-reviewer", model="opus"),
            ledger_row(id="3", agent="dcfs-implementer", model="sonnet"),
            ledger_row(id="4", agent="general", model="sonnet")), {
                ("survey", "haiku"), ("review", "opus"),
                ("worker", "sonnet"), ("unclassified", "sonnet")})

    def test_a_foreman_mode_foreman_does_not_write_is_unclassified(self):
        self.assertEqual(self.roles(
            ledger_row(id="1", agent="agy", model="gemini-3.8-flash",
                       notes="foreman mode=odd")),
            {("unclassified", "gemini-3.8-flash")})

    def test_a_review_row_of_an_orchestrator_run_is_not_a_worker(self):
        self.assertEqual(self.roles(
            ledger_row(id="1", agent="agy", model="gemini-3.8-flash",
                       notes="foreman mode=orchestrator; review1=244707; "
                       "review2=258345"),
            ledger_row(id="2", agent="agy", model="gemini-3.8-flash",
                       notes="foreman mode=orchestrator; review1=0; failed"),
            ledger_row(id="3", agent="claude-cli", model="claude-opus-5-5",
                       notes="foreman mode=orchestrator; worker=1; "
                       "review1=2")), {
                ("review", "gemini-3.8-flash"),
                ("worker", "claude-opus-5-5")})

    def test_a_model_name_has_no_blanks_and_never_an_effort(self):
        for spec, name in (
                (" claude-opus-5-5-high ", "claude-opus-5-5"),
                ("gemini-3.8-flash-low\n", "gemini-3.8-flash"),
                ("anthropic/claude-haiku-5-5-medium#low", "claude-haiku-5-5"),
                ("  ", base.NO_MODEL)):
            self.assertEqual(cost_data.canonical(spec), name, repr(spec))

    def test_jobs_after_now_are_not_demand(self):
        ledger = [
            ledger_row(id="1", step="25.1", agent="dcfs-implementer",
                       task_class="implementation", model="sonnet",
                       dispatched="2026-10-18T10:00:00Z"),
            ledger_row(id="2", step="25.2", agent="dcfs-implementer",
                       task_class="implementation", model="sonnet",
                       dispatched="2026-10-25T10:00:00Z")]
        now = datetime.datetime(2026, 10, 19, tzinfo=UTC)
        _, rate, _, _, _ = cost_data.demand(
            ledger, {}, fixture_readings(), {"25.1", "25.2"}, now, 7,
            ("README.md", None))
        self.assertAlmostEqual(rate, 1 / 7)

    def test_a_row_without_a_model_has_a_name_for_the_gap(self):
        self.assertEqual(
            self.roles(ledger_row(id="1", agent="dcfs-mechanical")),
            {("worker", base.NO_MODEL)})

    def test_a_run_with_a_count_foreman_could_not_report_is_not_split(self):
        runs = fixture_runs()
        runs["25.1"]["sessions"][1]["usage"]["total_tokens"] = None
        data = build(runs=runs)
        self.assertEqual([c for c in data["cells"] if c["role"] == "fix"], [])

    def test_a_row_with_no_usable_time_is_outside_any_window(self):
        rows = [ledger_row(id="1", agent="dcfs-mechanical", model="sonnet",
                           dispatched="")]
        everything = build(ledger=rows, findings=[], runs={})
        self.assertEqual(len(everything["cells"]), 1)
        windowed = build(ledger=rows, findings=[], runs={},
                         since="2026-01-01")
        self.assertEqual(windowed["cells"], [])

    def test_a_reviewer_column_names_a_model_in_any_spelling(self):
        for column, model in (
                ("dcfs-style-reviewer/claude-haiku-5-5/high",
                 "claude-haiku-5-5"),
                ("Argon/gemini-4-argon/high", "gemini-4-argon"),
                ("gemini-3.8-flash-medium", "gemini-3.8-flash"),
                ("Sonnet (fresh)", "sonnet"),
                ("dcfs-reviewer/opus/xhigh", "opus"),
                ("deepseek-shadow", "deepseek-shadow"),
                ("", base.NO_MODEL)):
            self.assertEqual(cost_data.finding_model(column), model, column)

    def test_a_model_is_its_pool_or_the_provider_that_bills_it(self):
        for agent, model, label in (
                ("claude-cli", "claude-sonnet-5-5", quota_share.CLAUDE_WEEK),
                ("dcfs-reviewer", "google/gemini-4-argon#high",
                 "paid:google"),
                ("dcfs-mechanical", "anthropic/claude-haiku-5-5#low",
                 "paid:anthropic"),
                ("dcfs-mechanical", "yubaba/qwen3.8-27b#medium", "unpooled"),
                ("dcfs-reviewer", "deepseek/deepseek-v4-pro#high",
                 "paid:deepseek"),
                ("dcfs-mechanical", "", "unpooled")):
            self.assertEqual(cost_data.pool_label(agent, model), label,
                             model)

    def test_an_api_entry_draws_no_weekly_pool(self):
        # F1152: model_chain.parse_entry gives an api/ entry foreman's api
        # backend, the claude CLI on the API credit, which no weekly pool
        # meters.
        for entry in ("api/claude-opus-5-5#medium", "api/claude-opus-5-5"):
            self.assertEqual(cost_data.entry_pool(entry)[1],
                             cost_data.UNPOOLED, entry)

    def test_gemini_job_attribution_does_not_depend_on_dispatch_day(self):
        self.assertEqual(cost_data.pool_label("agy", "gemini-4-argon-high"),
                         quota_share.GEMINI_WEEK)
        for dispatched, pool in (("2026-10-18T10:00:00Z",
                                  quota_share.GEMINI_WEEK),
                                 ("2026-11-10T10:00:00Z",
                                  quota_share.GEMINI_WEEK)):
            job = cost_data.row_job(ledger_row(
                agent="agy", model="gemini-4-argon-high",
                dispatched=dispatched), "worker")
            self.assertEqual(job.pool, pool, dispatched)

    def test_the_text_says_what_part_of_a_figure_is_left_out(self):
        def worker(id, **fields):
            return ledger_row(id=id, agent="dcfs-implementer",
                              task_class="implementation", **fields)

        data = build(ledger=[
            worker("1", model="sonnet", step="25.1", verdict="merged"),
            worker("2", model="sonnet", step="-"),
            worker("3", model="sonnet", step="25.1", tokens=""),
            worker("4", model="anthropic/claude-sonnet-5-5#low", rounds="3",
                   notes="cost $1.50"),
            worker("5", model="anthropic/claude-sonnet-5-5#low")],
            findings=[], runs={}, readings=fixture_readings())
        lines = cost_data.render_text(data).splitlines()
        alias = next(line for line in lines if "sonnet (alias)" in line)
        # Row 3 has no tokens, no row has a breakdown or a rounds count, and
        # rows 1 and 3 are of the merged 25.1.
        self.assertIn("2000 (unmeasured)", alias)
        self.assertIn("(+1 row unmeasured)", alias)
        self.assertIn("merged 2, not merged 0; 1 without a step", alias)
        self.assertIn("fix rounds unmeasured", alias)
        paid = next(line for line in lines if "claude-sonnet-5-5" in line)
        self.assertIn("$1.50 (+1 unmeasured)", paid)
        self.assertIn("fix rounds 3 (+1 unmeasured)", paid)

    def test_a_partly_recorded_token_breakdown_marks_the_gaps(self):
        text = cost_data.tokens_text({
            "total": 100, "input": 10, "output": None, "cache_read": 60,
            "cache_creation": None})
        self.assertEqual(text, "100 (10/?/60)")


UTC = datetime.timezone.utc
PLAN_NOW = datetime.datetime(2026, 10, 24, tzinfo=UTC)
PLAN_DATA = os.path.join(os.path.dirname(TESTDATA), "pool_price")
# The pool_price fixture: 5 steps queued, one merged a day, and each Claude
# step drawing 10 points of its week, each Gemini step 4 and agy Claude 5.
PLAN_DRAWN = {
    "Claude week": {"unit": "pct", "per_merged_step": 10.0},
    "Gemini week": {"unit": "pct", "per_merged_step": 4.0},
    "agy Claude/GPT week": {"unit": "pct", "per_merged_step": 5.0},
}
# The Claude week (window 10-20 to 10-27, 40% used now) has meter readings
# of 20% on 10-21 and 30% on 10-22 at noon; the 90% is the week before.
PLAN_READINGS = {
    quota_share.CLAUDE_WEEK: ("2026-10-27T00:00:00Z", [
        {"when": "2026-10-19T12:00:00Z", "actual": 90},
        {"when": "2026-10-21T00:00:00Z", "actual": 20},
        {"when": "2026-10-22T12:00:00Z", "actual": 30},
        {"when": "2026-10-24T00:00:00Z", "actual": 40}]),
}
CHAINS = """
[providers]
yubaba = "local"

[dcfs-mechanical]
models = ["anthropic/claude-haiku-5-5#low", "opencode-go/claude-haiku-5-5"]

[clerk]
models = ["yubaba/qwen3.8-27b#medium", "opencode-go/claude-haiku-5-5"]

[dcfs-reviewer]
models = ["anthropic/claude-opus-5-5#high"]

[survey]
models = ["yubaba/qwen3.8-27b#medium"]
"""


def plan_pools():
    with open(os.path.join(PLAN_DATA, "state.json"), encoding="utf-8") as f:
        return json.load(f)["pools"]


def plan_of(pools=None, now=PLAN_NOW, queue_steps=5, merge_rate=1.0,
            readings=None, marks=None, chains=CHAINS, role_costs=(),
            jobs=(), busy=None):
    """cost_data.plan over the pool_price fixture and CHAINS."""
    with tempfile.TemporaryDirectory() as tmp:
        path = os.path.join(tmp, "model_availability.json")
        with open(path, "w", encoding="utf-8") as f:
            json.dump({"marks": marks or {}}, f)
        avail = model_chain.Availability(path)
    return cost_data.plan(
        plan_pools() if pools is None else pools, now,
        copy.deepcopy(PLAN_READINGS if readings is None else readings),
        queue_steps, merge_rate, copy.deepcopy(PLAN_DRAWN),
        model_chain.parse_chains(chains, "chains.toml"), avail,
        role_costs=list(role_costs), jobs=jobs, busy=busy)


def plan_pool(result, name):
    found = [p for p in result["pools"] if p["pool"] == name]
    assert len(found) == 1, (name, [p["pool"] for p in result["pools"]])
    return found[0]


def pick_of(result, role):
    return next(p for p in result["picks"] if p["role"] == role)


def pool_changed(name, **changes):
    pools = plan_pools()
    next(p for p in pools if p["name"] == name).update(changes)
    return pools


class PlanPoolTest(unittest.TestCase):
    """Each subscription pool against its target line, at 2026-10-24T00:00Z.

    The Claude week began 10-20 and resets 10-27: 4 of its 7 days are gone,
    so its line (0% at the last reset, 100% at the next) stands at 4/7 of
    100 = 57.14% and 40% used is 17.14 points below it. 3 days are left and
    the queue's 5 steps at one merged step a day ask for 3 x 10 = 30 points
    of the 60 left: 70% at the reset, a price of 30 / 60 = 0.5.
    """

    def test_the_target_line_runs_from_the_last_reset_to_100_at_the_next(self):
        claude = plan_pool(plan_of(), "Claude week")
        self.assertEqual(claude["window_start"], "2026-10-20T00:00:00Z")
        self.assertEqual(claude["resets"], "2026-10-27T00:00:00Z")
        self.assertEqual(claude["target"], [
            {"when": "2026-10-20T00:00:00Z", "pct": 0.0},
            {"when": "2026-10-27T00:00:00Z", "pct": 100.0}])

    def test_the_pool_is_placed_against_the_line_by_the_time_gone(self):
        claude = plan_pool(plan_of(), "Claude week")
        self.assertAlmostEqual(claude["elapsed_pct"], 100 * 4 / 7)
        self.assertEqual(claude["used_pct"], 40)
        self.assertAlmostEqual(claude["gap_pct"], 40 - 100 * 4 / 7)
        # A pool that has spent nothing of a window just begun is on the line
        # plus what it has spent: the Gemini week began now with 30% used.
        gemini = plan_pool(plan_of(), "Gemini week")
        self.assertAlmostEqual(gemini["elapsed_pct"], 0.0)
        self.assertAlmostEqual(gemini["gap_pct"], 30.0)

    def test_the_spending_so_far_is_the_meter_readings_of_the_window(self):
        claude = plan_pool(plan_of(), "Claude week")
        # The week before's 90% is not this week's; the window begins at 0.
        self.assertEqual(claude["spent"], [
            {"when": "2026-10-20T00:00:00Z", "used_pct": 0.0},
            {"when": "2026-10-21T00:00:00Z", "used_pct": 20},
            {"when": "2026-10-22T12:00:00Z", "used_pct": 30},
            {"when": "2026-10-24T00:00:00Z", "used_pct": 40}])

    def test_a_pool_with_no_history_has_its_current_reading_alone(self):
        gemini = plan_pool(plan_of(), "Gemini week")
        self.assertEqual(gemini["spent"], [
            {"when": "2026-10-24T00:00:00Z", "used_pct": 30}])
        agy = plan_pool(plan_of(), "agy Claude/GPT week")
        self.assertEqual(agy["spent"], [
            {"when": "2026-10-21T00:00:00Z", "used_pct": 0.0},
            {"when": "2026-10-24T00:00:00Z", "used_pct": 100}])

    def test_a_reading_with_no_figure_is_not_a_point_of_the_spending(self):
        readings = copy.deepcopy(PLAN_READINGS)
        readings[quota_share.CLAUDE_WEEK][1].append(
            {"when": "2026-10-23T00:00:00Z", "actual": None})
        claude = plan_pool(plan_of(readings=readings), "Claude week")
        self.assertNotIn(None, [q["used_pct"] for q in claude["spent"]])
        self.assertEqual(len(claude["spent"]), 4)

    def test_a_reading_after_now_is_not_yet_spent(self):
        readings = copy.deepcopy(PLAN_READINGS)
        readings[quota_share.CLAUDE_WEEK][1].append(
            {"when": "2026-10-25T00:00:00Z", "actual": 55})
        claude = plan_pool(plan_of(readings=readings), "Claude week")
        self.assertEqual(claude["spent"][-1]["used_pct"], 40)

    def test_a_reading_after_the_reset_is_the_next_windows(self):
        readings = copy.deepcopy(PLAN_READINGS)
        readings[quota_share.CLAUDE_WEEK][1].append(
            {"when": "2026-10-27T00:30:00Z", "actual": 5})
        later = datetime.datetime(2026, 10, 27, 1, tzinfo=UTC)
        claude = plan_pool(plan_of(now=later, readings=readings),
                           "Claude week")
        self.assertEqual(claude["spent"][-1],
                         {"when": "2026-10-24T00:00:00Z", "used_pct": 40})

    def test_a_pool_read_at_no_time_is_read_at_the_reset_once_it_has_one(self):
        later = datetime.datetime(2026, 10, 27, 1, tzinfo=UTC)
        pools = pool_changed("Claude week", read_at=None)
        claude = plan_pool(plan_of(pools=pools, now=later), "Claude week")
        self.assertEqual(claude["spent"][-1],
                         {"when": "2026-10-27T00:00:00Z", "used_pct": 40})

    def test_the_forecast_at_the_reset_is_the_queues_demand_on_top(self):
        claude = plan_pool(plan_of(), "Claude week")
        self.assertAlmostEqual(claude["steps_by_reset"], 3)
        self.assertAlmostEqual(claude["demand_pct"], 30)
        self.assertAlmostEqual(claude["forecast_pct"], 70)
        self.assertAlmostEqual(claude["remaining_pct"], 60)
        self.assertAlmostEqual(claude["days_to_reset"], 3)
        # A week away the whole queue is asked for: 5 steps of 4 points.
        gemini = plan_pool(plan_of(), "Gemini week")
        self.assertAlmostEqual(gemini["forecast_pct"], 50)

    def test_a_forecast_past_the_whole_pool_is_kept_past_100(self):
        claude = plan_pool(plan_of(pool_changed("Claude week", used_pct=80)),
                           "Claude week")
        self.assertAlmostEqual(claude["forecast_pct"], 110)
        self.assertAlmostEqual(claude["price"], 1.0)

    def test_the_price_falls_to_zero_at_the_reset(self):
        curve = plan_pool(plan_of(), "Claude week")["curve"]
        self.assertEqual(len(curve), cost_data.CURVE_SAMPLES + 1)
        self.assertEqual(curve[0], {"when": "2026-10-24T00:00:00Z",
                                    "price": 0.5})
        # 1.5 days left: 1.5 steps x 10 points of the 60 left.
        self.assertEqual(curve[6]["when"], "2026-10-25T12:00:00Z")
        self.assertAlmostEqual(curve[6]["price"], 0.25)
        self.assertEqual(curve[-1], {"when": "2026-10-27T00:00:00Z",
                                     "price": 0.0})
        prices = [point["price"] for point in curve]
        self.assertEqual(prices, sorted(prices, reverse=True))

    def test_the_curve_starts_at_the_price_now_for_every_priced_pool(self):
        result = plan_of()
        for pool in result["pools"]:
            if pool["curve"]:
                self.assertAlmostEqual(pool["curve"][0]["price"],
                                       pool["price"], msg=pool["pool"])
                self.assertEqual(pool["curve"][-1]["price"], 0.0)

    def test_an_exhausted_pool_is_priced_full_until_the_reset(self):
        agy = plan_pool(plan_of(), "agy Claude/GPT week")
        self.assertEqual(agy["status"], "exhausted")
        self.assertIsNone(agy["forecast_pct"])
        self.assertEqual(agy["price"], 1.0)
        self.assertEqual([p["price"] for p in agy["curve"]],
                         [1.0] * cost_data.CURVE_SAMPLES + [0.0])

    def test_a_pool_without_cost_data_has_no_price_and_says_why(self):
        monthly = plan_pool(plan_of(), "OpenCode Go")
        self.assertIsNone(monthly["price"])
        self.assertEqual(monthly["curve"], [])
        self.assertIsNone(monthly["forecast_pct"])
        self.assertIn("no weekly cost data", monthly["reason"])
        # Its line and its reading are still known.
        self.assertEqual(monthly["target"][1]["when"], "2026-11-24T00:00:00Z")
        self.assertEqual(monthly["used_pct"], 5)

    def test_a_pool_no_merged_step_drew_is_priced_zero_all_the_way(self):
        go = plan_pool(plan_of(), "OpenCode Go week")
        self.assertEqual({p["price"] for p in go["curve"]}, {0.0})
        self.assertAlmostEqual(go["forecast_pct"], go["used_pct"])

    def test_a_pool_with_no_reading_has_a_line_and_nothing_else(self):
        gemini = plan_pool(plan_of(pool_changed("Gemini week", used_pct=None)),
                           "Gemini week")
        self.assertEqual(gemini["spent"], [])
        self.assertIsNone(gemini["gap_pct"])
        self.assertIsNone(gemini["forecast_pct"])
        self.assertEqual(gemini["curve"], [])
        self.assertEqual(len(gemini["target"]), 2)
        self.assertIn("reading", gemini["reason"])

    def test_a_window_that_has_reset_has_no_curve(self):
        later = datetime.datetime(2026, 10, 27, 1, tzinfo=UTC)
        claude = plan_pool(plan_of(now=later), "Claude week")
        self.assertEqual(claude["curve"], [])
        self.assertEqual(claude["price"], 0.0)

    def test_only_the_pools_that_are_spent_a_week_at_a_time_are_planned(self):
        names = [p["pool"] for p in plan_of()["pools"]]
        self.assertEqual(names, [
            "Claude week", "Gemini week", "agy Claude/GPT week",
            "OpenCode Go week", "OpenCode Go"])

    def test_the_demand_it_forecasts_from_is_named(self):
        result = plan_of()
        self.assertEqual(result["forecast"], {"queue_steps": 5,
                                              "merge_rate": 1.0})
        self.assertEqual(result["now"], "2026-10-24T00:00:00Z")

    def test_an_unreadable_queue_forecasts_nothing(self):
        claude = plan_pool(plan_of(queue_steps=None), "Claude week")
        self.assertIsNone(claude["forecast_pct"])
        self.assertIn("queue", claude["reason"])
        self.assertEqual(claude["curve"], [])


class Figure:
    """The parts of a cost_data.Job the reserve reads."""

    def __init__(self, pool_name, role, pct):
        self.pool, self.role, self.pct = pool_name, role, pct


class ReservePlanTest(unittest.TestCase):
    """The reserve of each pool in the plan, at 2026-10-24T00:00Z.

    The Go week (10% used) resets in 2 days. Five steps are queued and one
    merges a day, so 2 merges are expected: at the cited default of 7.2
    points a deciding review that is a reserve of 14.4, with 90 - 14.4 =
    75.6 free.
    """

    GO = "OpenCode Go week"

    def go(self, **kwargs):
        return plan_pool(plan_of(**kwargs), self.GO)

    def test_the_reserve_is_expected_merges_times_points_per_review(self):
        reserve = self.go()["reserve"]
        self.assertAlmostEqual(reserve["expected_merges"], 2.0)
        self.assertAlmostEqual(reserve["remaining_pct"], 90.0)
        self.assertAlmostEqual(reserve["reserve_pct"], 14.4)
        self.assertAlmostEqual(reserve["free_pct"], 75.6)
        self.assertEqual(reserve["state"], "open")
        self.assertEqual(reserve["review"]["source"], "default")

    def test_measured_reviews_replace_the_default(self):
        jobs = [Figure(self.GO, "review", p) for p in (2.0, 4.0, 9.0)]
        reserve = self.go(jobs=jobs)["reserve"]
        self.assertEqual(reserve["review"]["source"], "measured")
        self.assertAlmostEqual(reserve["reserve_pct"], 10.0)

    def test_a_pool_with_less_free_than_nothing_is_reviews_only(self):
        pools = pool_changed(self.GO, used_pct=95)
        reserve = plan_pool(plan_of(pools), self.GO)["reserve"]
        self.assertEqual(reserve["state"], "reviews only")
        self.assertEqual(reserve["free_pct"], 0.0)

    def test_a_used_up_pool_is_closed(self):
        pools = pool_changed(self.GO, used_pct=100)
        reserve = plan_pool(plan_of(pools), self.GO)["reserve"]
        self.assertEqual(reserve["state"], "closed")

    def test_a_pool_with_no_reading_is_closed_and_says_why(self):
        pools = pool_changed(self.GO, used_pct=None)
        reserve = plan_pool(plan_of(pools), self.GO)["reserve"]
        self.assertEqual(reserve["state"], "closed")
        self.assertIn("no reading", reserve["why"])

    def test_a_pool_with_no_review_figure_keeps_no_reserve(self):
        reserve = plan_pool(plan_of(), "Claude week")["reserve"]
        self.assertEqual(reserve["review"]["source"], "none")
        self.assertEqual(reserve["reserve_pct"], 0.0)
        self.assertEqual(reserve["state"], "open")

    def test_the_reserve_curve_falls_to_zero_at_the_reset(self):
        curve = self.go()["reserve_curve"]
        self.assertEqual(len(curve), cost_data.CURVE_SAMPLES + 1)
        self.assertEqual(curve[0], {"when": "2026-10-24T00:00:00Z",
                                    "reserve_pct": 14.4})
        # Halfway there is one day, one merge, 7.2 points.
        self.assertEqual(curve[6]["when"], "2026-10-25T00:00:00Z")
        self.assertAlmostEqual(curve[6]["reserve_pct"], 7.2)
        self.assertEqual(curve[-1], {"when": "2026-10-26T00:00:00Z",
                                     "reserve_pct": 0.0})

    def test_a_reading_of_a_window_that_has_ended_keeps_no_reserve(self):
        pools = pool_changed(self.GO, resets="2026-10-23T00:00:00Z")
        row = plan_pool(plan_of(pools), self.GO)
        self.assertEqual(row["reserve"]["state"], "closed")
        self.assertIsNone(row["reserve"]["reserve_pct"])
        self.assertIn("ended", row["reserve"]["why"])
        self.assertEqual(row["reserve_curve"], [])
        self.assertIsNone(row["spend_forecast"])

    def test_a_pool_with_no_reading_has_no_curve(self):
        pools = pool_changed(self.GO, used_pct=None)
        self.assertEqual(plan_pool(plan_of(pools), self.GO)["reserve_curve"],
                         [])

    def test_the_spend_forecast_is_the_recent_rate_to_the_crossing(self):
        # 50% at noon the day before, 90% now: 80 points a day. 10 are left
        # and 14.4 are reserved: across the reserve now.
        readings = {quota_share.GO_WEEK: ("2026-10-26T00:00:00Z", [
            {"when": "2026-10-23T12:00:00Z", "actual": 50}])}
        pools = pool_changed(self.GO, used_pct=90)
        row = plan_pool(plan_of(pools, readings=readings), self.GO)
        self.assertAlmostEqual(row["spend_forecast"]["rate_pct_per_day"], 80.0)
        self.assertEqual(row["spend_forecast"]["crosses"],
                         "2026-10-24T00:00:00Z")

    def test_a_slow_rate_runs_to_the_reset(self):
        # The Claude week: 30% at noon on the 22nd, 40% now, 10 in 1.5 days.
        # No reserve, 60 left: 20 points are spent by the reset, 40 are lost.
        row = plan_pool(plan_of(), "Claude week")
        forecast = row["spend_forecast"]
        self.assertAlmostEqual(forecast["rate_pct_per_day"], 10 / 1.5)
        self.assertIsNone(forecast["crosses"])
        self.assertEqual(forecast["points"][-1]["when"],
                         "2026-10-27T00:00:00Z")
        self.assertAlmostEqual(forecast["points"][-1]["remaining_pct"], 40.0)

    def test_a_pool_with_no_rate_has_no_spend_forecast(self):
        pools = pool_changed(self.GO, window_start=None)
        row = plan_pool(plan_of(pools), self.GO)
        self.assertIsNone(row["spend_forecast"])

    def test_the_notes_say_what_the_reserve_is_for(self):
        notes = plan_of()["notes"]
        self.assertTrue(any("reserve" in n and "deciding reviews" in n
                            for n in notes), notes)


class FreePoolBusyTest(unittest.TestCase):
    """How busy the free, rate-limited pools were in the day to 12:30 on
    2026-10-24: 24 hours from 13:00 on the 23rd to 13:00 on the 24th."""

    NOW = datetime.datetime(2026, 10, 24, 12, 30, tzinfo=UTC)

    def busy(self, *rows):
        return cost_data.free_pool_busy(list(rows), self.NOW)

    def pool(self, result, provider):
        return next(p for p in result if p["provider"] == provider)

    def row(self, when, model, tokens="1000"):
        return ledger_row(dispatched=when, model=model, tokens=tokens)

    def test_the_three_free_pools_are_listed_with_24_hours_each(self):
        result = self.busy()
        self.assertEqual([p["provider"] for p in result],
                         ["nvidia", "cloudflare-workers-ai", "yubaba"])
        for pool_ in result:
            self.assertEqual(len(pool_["hours"]), 24)
            self.assertEqual(pool_["hours"][0]["start"],
                             "2026-10-23T13:00:00Z")
            self.assertEqual(pool_["hours"][-1]["start"],
                             "2026-10-24T12:00:00Z")

    def test_a_job_is_counted_in_the_hour_it_was_dispatched(self):
        result = self.busy(
            self.row("2026-10-24T12:10:00Z", "nvidia/z-ai/glm-5.3-flash"),
            self.row("2026-10-24T12:20:00Z", "nvidia/z-ai/glm-5.3-flash",
                     "500"),
            self.row("2026-10-23T13:00:00Z", "nvidia/x"))
        nvidia = self.pool(result, "nvidia")
        self.assertEqual(nvidia["hours"][-1]["jobs"], 2)
        self.assertEqual(nvidia["hours"][-1]["tokens"], 1500)
        self.assertEqual(nvidia["hours"][0]["jobs"], 1)
        self.assertEqual(nvidia["jobs"], 3)
        self.assertEqual(nvidia["idle_hours"], 22)

    def test_an_idle_pool_is_idle_every_hour(self):
        yubaba = self.pool(self.busy(), "yubaba")
        self.assertEqual((yubaba["jobs"], yubaba["idle_hours"]), (0, 24))

    def test_a_job_before_the_day_or_of_another_provider_is_not_counted(self):
        result = self.busy(
            self.row("2026-10-23T12:59:59Z", "yubaba/qwen3.8-27b#medium"),
            self.row("2026-10-24T11:00:00Z", "opencode-go/kimi-k3"),
            self.row("2026-10-24T11:00:00Z", "opencode/big-pickle#default"))
        self.assertEqual({p["jobs"] for p in result}, {0})

    def test_a_row_with_only_a_date_has_no_hour_and_is_left_out(self):
        result = self.busy(self.row("2026-10-24", "yubaba/qwen3.8-27b"))
        self.assertEqual(self.pool(result, "yubaba")["jobs"], 0)

    def test_the_provider_is_matched_in_lower_case(self):
        result = self.busy(self.row("2026-10-24T11:00:00Z", "NVIDIA/x"))
        self.assertEqual(self.pool(result, "nvidia")["jobs"], 1)

    def test_a_job_with_no_token_count_adds_no_tokens(self):
        result = self.busy(self.row("2026-10-24T11:00:00Z", "nvidia/x", ""))
        hour = self.pool(result, "nvidia")["hours"][-2]
        self.assertEqual((hour["jobs"], hour["tokens"]), (1, 0))

    def test_the_plan_carries_the_busy_rows(self):
        busy = self.busy()
        self.assertEqual(plan_of(busy=busy)["free_pools"], busy)
        self.assertEqual(plan_of()["free_pools"], [])


class PicksTest(unittest.TestCase):
    """Which pool `model_chain.py pick` would draw for each role now.

    The Anthropic credit of the fixture is paused, so `anthropic/*` is
    skipped for that; the marks in these tests skip the rest.
    """

    def test_the_pick_is_the_first_model_not_blocked(self):
        mechanical = pick_of(plan_of(), "dcfs-mechanical")
        self.assertEqual(mechanical["model"], "opencode-go/claude-haiku-5-5")
        self.assertEqual(mechanical["pool"], "OpenCode Go week")
        # The price is the pool's, from its plan entry: nothing drew it.
        self.assertEqual(mechanical["price"], 0.0)
        self.assertEqual(mechanical["unit"], "pp per pp")

    def test_a_skipped_model_says_why(self):
        mechanical = pick_of(plan_of(), "dcfs-mechanical")
        self.assertEqual(len(mechanical["skipped"]), 1)
        skipped = mechanical["skipped"][0]
        self.assertEqual(skipped["model"], "anthropic/claude-haiku-5-5#low")
        self.assertIn("Anthropic credit", skipped["why"])
        self.assertIn("paused", skipped["why"])
        self.assertIn("chain order", mechanical["why"])

    def test_a_mark_skips_a_model_and_is_named(self):
        marks = {"yubaba": {"until": "2026-10-25T00:00:00Z",
                            "reason": "queue full"}}
        clerk = pick_of(plan_of(marks=marks), "clerk")
        self.assertEqual(clerk["model"], "opencode-go/claude-haiku-5-5")
        self.assertIn("queue full", clerk["skipped"][0]["why"])

    def test_the_go_reserve_mark_skips_go_for_a_role_that_is_not_a_reviewer(
            self):
        marks = {"opencode-go@non-deciding": {"until": "2026-10-25T00:00:00Z",
                                              "reason": "Go reserve"}}
        mechanical = pick_of(plan_of(marks=marks), "dcfs-mechanical")
        self.assertIsNone(mechanical["model"])
        skipped = {k["model"]: k["why"] for k in mechanical["skipped"]}
        self.assertIn("Go reserve", skipped["opencode-go/claude-haiku-5-5"])

    def test_a_local_model_draws_no_pool(self):
        clerk = pick_of(plan_of(), "clerk")
        self.assertEqual(clerk["model"], "yubaba/qwen3.8-27b#medium")
        self.assertEqual(clerk["pool"], cost_data.UNPOOLED)
        self.assertIsNone(clerk["price"])
        self.assertEqual(clerk["skipped"], [])

    def test_a_paid_model_draws_the_paid_pool_at_its_dollar_price(self):
        pools = pool_changed("Anthropic credit", status="ok")
        reviewer = pick_of(plan_of(pools), "dcfs-reviewer")
        self.assertEqual(reviewer["model"], "anthropic/claude-opus-5-5#high")
        self.assertEqual(reviewer["pool"], "paid:anthropic")
        self.assertAlmostEqual(reviewer["price"], 100 / (200 * 7 / 30))
        self.assertEqual(reviewer["unit"], "pp per usd")

    def test_a_role_with_every_model_blocked_has_no_pick(self):
        reviewer = pick_of(plan_of(), "dcfs-reviewer")
        self.assertIsNone(reviewer["model"])
        self.assertIsNone(reviewer["pool"])
        self.assertIn("every model", reviewer["why"])
        self.assertEqual(len(reviewer["skipped"]), 1)

    def test_roles_without_a_chain_are_not_listed(self):
        roles = [p["role"] for p in plan_of()["picks"]]
        self.assertEqual(roles, ["dcfs-mechanical", "dcfs-reviewer", "clerk",
                                 "survey"])

    def test_the_result_says_the_pick_is_by_loss(self):
        notes = plan_of()["notes"]
        self.assertTrue(any("by loss" in n and "pick_cost" in n
                            and "asks no admission view" in n
                            for n in notes), notes)
        self.assertFalse(any("expected cost" in n for n in notes), notes)
        self.assertFalse(any("later slice" in n for n in notes), notes)

    def test_a_role_without_tiers_says_it_goes_by_chain_order(self):
        mechanical = pick_of(plan_of(), "dcfs-mechanical")
        self.assertIn("declares no tiers", mechanical["why"])


def role_costs_of():
    return [dict(role="worker", model="claude-sonnet-5-5",
                 pool="Claude week", unit="pct", steps=4, unmeasured=0,
                 per_step=6.0)] + [
        dict(role="worker", model="kimi-k3", pool="OpenCode Go week",
             unit="pct", steps=3, unmeasured=1, per_step=3.0),
        dict(role="worker", model="claude-sonnet-5-5", pool="paid:anthropic",
             unit="usd", steps=1, unmeasured=0, per_step=0.5)]


# Entries of every kind a chain can name, each with the pool it draws: the
# Claude Max route, Go, an agy model no merged step has used, the paid
# credit (paused in the fixture), a local server, a paid provider with no
# pool and a free one.
TIERED = """
[providers]
yubaba = "local"
openrouter = "paid"
nvidia = "free"

[dcfs-implementer]
models = [
  "max/claude-sonnet-5-5#medium",
  "opencode-go/kimi-k3",
  "agy/gemini-3.8-flash-high",
  "anthropic/claude-sonnet-5-5#medium",
  "yubaba/qwen3.8-27b#medium",
  "openrouter/deepseek/deepseek-v4-pro",
  "nvidia/z-ai/glm-5.3-flash",
]
tiers = [0, 0, 0, 1, 1, 1, 1]
tier_penalty = 1.0
"""
IMPLEMENTER = "dcfs-implementer"


def facts_of(result, entry, role=IMPLEMENTER):
    return result["facts"][role][entry]


class RoleCostTest(unittest.TestCase):
    """build()["role_costs"]: what a model drew in a role for a merged step.

    The rows are 1,000,000 tokens each unless said, in the Claude week that
    ended 10-23, where the meter peaked at 40%: with 5,000,000 tokens of the
    week that is 8% per million.
    """

    def row(self, id, step, role, tokens="1000000", **extra):
        fields = dict(
            id=id, step=step, agent="dcfs-implementer",
            task_class="implementation", model="claude-sonnet-5-5",
            tokens=tokens)
        if role == "review":
            fields.update(agent="dcfs-reviewer", task_class="review")
        fields.update(extra)
        return ledger_row(**fields)

    def costs(self, *rows, **kwargs):
        merged = kwargs.pop("merged", {"25.1", "25.2", "25.4"})
        return build(ledger=list(rows), findings=[], runs={}, merged=merged,
                     **kwargs)["role_costs"]

    def rows(self):
        return [self.row("w1", "25.1", "worker"),
                self.row("w2", "25.2", "worker", tokens="2000000"),
                self.row("w3", "25.3", "worker"),
                self.row("r1", "25.1", "review")]

    def one(self, costs, role, model, pool):
        found = [c for c in costs if (c["role"], c["model"], c["pool"]) ==
                 (role, model, pool)]
        self.assertEqual(len(found), 1, costs)
        return found[0]

    def test_the_cost_is_the_mean_over_the_merged_steps_of_the_role(self):
        worker = self.one(self.costs(*self.rows()), "worker",
                          "claude-sonnet-5-5", quota_share.CLAUDE_WEEK)
        # 25.1 drew 8 and 25.2 drew 16.
        self.assertAlmostEqual(worker["per_step"], 12.0)
        self.assertEqual((worker["steps"], worker["unmeasured"]), (2, 0))
        self.assertEqual(worker["unit"], "pct")

    def test_each_role_of_a_model_is_its_own_cost(self):
        review = self.one(self.costs(*self.rows()), "review",
                          "claude-sonnet-5-5", quota_share.CLAUDE_WEEK)
        self.assertAlmostEqual(review["per_step"], 8.0)
        self.assertEqual(review["steps"], 1)

    def test_a_step_that_did_not_merge_is_not_counted(self):
        # w3 is 25.3, not merged: it drew 8 and is in no mean.
        worker = self.one(self.costs(*self.rows()), "worker",
                          "claude-sonnet-5-5", quota_share.CLAUDE_WEEK)
        self.assertEqual(worker["steps"], 2)

    def test_a_step_with_no_figure_is_left_out_and_counted_unmeasured(self):
        rows = self.rows() + [self.row("w4", "25.4", "worker", tokens="")]
        worker = self.one(self.costs(*rows), "worker", "claude-sonnet-5-5",
                          quota_share.CLAUDE_WEEK)
        self.assertEqual((worker["steps"], worker["unmeasured"]), (3, 1))
        self.assertAlmostEqual(worker["per_step"], 12.0)

    def test_a_cost_nobody_measured_is_none_not_zero(self):
        costs = self.costs(self.row("w4", "25.4", "worker", tokens=""))
        worker = self.one(costs, "worker", "claude-sonnet-5-5",
                          quota_share.CLAUDE_WEEK)
        self.assertIsNone(worker["per_step"])
        self.assertEqual((worker["steps"], worker["unmeasured"]), (1, 1))

    def test_a_paid_model_costs_the_dollars_its_notes_record(self):
        costs = self.costs(self.row(
            "p", "25.1", "worker", model="anthropic/claude-haiku-5-5",
            agent="dcfs-implementer", notes="cost $2.00"))
        paid = self.one(costs, "worker", "claude-haiku-5-5", "paid:anthropic")
        self.assertEqual(paid["unit"], "usd")
        self.assertAlmostEqual(paid["per_step"], 2.0)

    def test_a_paid_row_without_a_cost_is_unmeasured_not_free(self):
        costs = self.costs(self.row(
            "p", "25.1", "worker", model="anthropic/claude-haiku-5-5"))
        paid = self.one(costs, "worker", "claude-haiku-5-5", "paid:anthropic")
        self.assertIsNone(paid["per_step"])

    def test_free_and_local_models_draw_no_pool_and_are_not_listed(self):
        costs = self.costs(self.row(
            "f", "25.1", "worker", model="nvidia/z-ai/glm-5.3-flash"))
        self.assertEqual(costs, [])

    def test_the_window_does_not_cut_a_models_history(self):
        costs = self.costs(*self.rows(), since="2026-10-19")
        worker = self.one(costs, "worker", "claude-sonnet-5-5",
                          quota_share.CLAUDE_WEEK)
        self.assertEqual(worker["steps"], 2)

    def test_a_job_after_the_end_is_not_counted(self):
        rows = self.rows() + [self.row(
            "late", "25.2", "worker", dispatched="2026-10-25T10:00:00Z")]
        costs = self.costs(*rows, until="2026-10-21")
        worker = self.one(costs, "worker", "claude-sonnet-5-5",
                          quota_share.CLAUDE_WEEK)
        # The late job is in a week with no reading: it would leave 25.2
        # unmeasured.
        self.assertEqual((worker["steps"], worker["unmeasured"]), (2, 0))
        self.assertAlmostEqual(worker["per_step"], 12.0)

    def test_the_costs_are_in_the_json_of_data(self):
        data = build()
        json.dumps(data["role_costs"])
        self.assertTrue(any(c["role"] == "worker" for c in data["role_costs"]))


class FactsTest(unittest.TestCase):
    """The facts `pick` is chosen from, per entry of each role's chain, at
    PLAN_NOW with the pool_price fixture: Claude week priced 0.5, Go week 0
    (no merged step drew it), Gemini week 2/7, the Anthropic credit 100 /
    (200 x 7 / 30) points a dollar."""

    def setUp(self):
        self.result = plan_of(chains=TIERED, role_costs=role_costs_of())

    def test_sol_is_priced_from_chatgpt_plus_not_as_paid_unpooled(self):
        facts = cost_data.entry_facts(
            "openai/gpt-6.1-sol", "dcfs-mechanical", "subscription",
            {"ChatGPT Plus week": {"price": 0.5, "unit": "pp",
                                   "load": 0.5}}, {})
        self.assertEqual(facts["pool"], "ChatGPT Plus week")
        self.assertEqual(facts["price"], 0.5)
        self.assertTrue(facts["surplus"])

    def test_a_subscription_entry_is_its_pools_price_and_its_cost(self):
        facts = facts_of(self.result, "max/claude-sonnet-5-5#medium")
        self.assertEqual(facts["pool"], "Claude week")
        self.assertAlmostEqual(facts["price"], 0.5)
        self.assertEqual(facts["price_unit"], "pp per pp")
        self.assertAlmostEqual(facts["per_merge"], 6.0)
        self.assertEqual(facts["per_merge_unit"], "pp")
        self.assertEqual(facts["merged_steps"], 4)

    def test_the_price_is_the_pool_price_of_the_plan(self):
        claude = plan_pool(self.result, "Claude week")
        self.assertEqual(
            facts_of(self.result, "max/claude-sonnet-5-5#medium")["price"],
            claude["price"])

    def test_a_go_entry_is_priced_by_the_go_week(self):
        facts = facts_of(self.result, "opencode-go/kimi-k3")
        self.assertEqual(facts["pool"], "OpenCode Go week")
        self.assertEqual(facts["price"], 0.0)
        self.assertAlmostEqual(facts["per_merge"], 3.0)
        # Of its 3 merged steps one had a job with no figure.
        self.assertEqual(facts["merged_steps"], 2)

    def test_an_entry_no_merged_step_used_has_no_cost_and_says_why(self):
        facts = facts_of(self.result, "agy/gemini-3.8-flash-high")
        self.assertEqual(facts["pool"], "Gemini week")
        self.assertAlmostEqual(facts["price"], 20 / 70)
        self.assertIsNone(facts["per_merge"])
        self.assertEqual(facts["merged_steps"], 0)
        self.assertIn("no merged step", facts["per_merge_why"])

    def test_a_paid_entry_costs_dollars_at_the_exchange_rate(self):
        facts = facts_of(self.result, "anthropic/claude-sonnet-5-5#medium")
        self.assertEqual(facts["pool"], "paid:anthropic")
        self.assertAlmostEqual(facts["price"], 100 / (200 * 7 / 30))
        self.assertEqual(facts["price_unit"], "pp per usd")
        self.assertAlmostEqual(facts["per_merge"], 0.5)
        self.assertEqual(facts["per_merge_unit"], "usd")

    def test_the_same_model_in_two_pools_has_a_cost_in_each(self):
        facts = facts_of(self.result, "max/claude-sonnet-5-5#medium")
        paid = facts_of(self.result, "anthropic/claude-sonnet-5-5#medium")
        self.assertNotEqual(facts["per_merge"], paid["per_merge"])

    def test_a_local_or_free_entry_draws_no_pool_and_costs_nothing(self):
        for entry in ("yubaba/qwen3.8-27b#medium",
                      "nvidia/z-ai/glm-5.3-flash"):
            with self.subTest(entry=entry):
                facts = facts_of(self.result, entry)
                self.assertEqual(facts["pool"], cost_data.UNPOOLED)
                self.assertEqual((facts["price"], facts["per_merge"]), (0, 0))
                self.assertIn("no weekly pool", facts["price_why"])

    def test_a_paid_provider_with_no_pool_is_unmeasured_not_free(self):
        facts = facts_of(self.result, "openrouter/deepseek/deepseek-v4-pro")
        self.assertEqual(facts["pool"], cost_data.UNPOOLED)
        self.assertIsNone(facts["price"])
        self.assertIn("no pool", facts["price_why"])

    def test_a_pool_with_no_reading_has_no_price_and_says_why(self):
        pools = pool_changed("Claude week", used_pct=None)
        facts = facts_of(plan_of(pools, chains=TIERED,
                                 role_costs=role_costs_of()),
                         "max/claude-sonnet-5-5#medium")
        self.assertIsNone(facts["price"])
        self.assertIn("no reading", facts["price_why"])
        self.assertAlmostEqual(facts["per_merge"], 6.0)

    def test_a_measured_cost_with_none_is_unmeasured_and_says_why(self):
        costs = role_costs_of()
        costs[0]["per_step"] = None
        costs[0]["steps"], costs[0]["unmeasured"] = 1, 1
        facts = facts_of(plan_of(chains=TIERED, role_costs=costs),
                         "max/claude-sonnet-5-5#medium")
        self.assertIsNone(facts["per_merge"])
        self.assertIn("no figure", facts["per_merge_why"])
        self.assertEqual(facts["merged_steps"], 0)

    def test_a_pool_whose_forecast_leaves_points_unspent_has_a_surplus(self):
        # The Claude week's demand before its reset is half what is left
        # (price 0.5): the rest would expire unspent (F965, Main 431).
        self.assertIs(facts_of(
            self.result, "max/claude-sonnet-5-5#medium")["surplus"], True)

    def test_an_exhausted_pool_has_no_surplus(self):
        pools = pool_changed("Claude week", used_pct=100)
        facts = facts_of(plan_of(pools, chains=TIERED,
                                 role_costs=role_costs_of()),
                         "max/claude-sonnet-5-5#medium")
        self.assertIs(facts["surplus"], False)

    def test_a_pool_the_forecast_overdraws_has_no_surplus(self):
        chains = model_chain.Chains(
            {IMPLEMENTER: model_chain.Role(
                ("max/claude-sonnet-5-5#high",), ())}, {})
        facts = cost_data.chain_facts(
            chains, {"Claude week": {"price": 1.0, "unit": "pp per pp",
                                     "reason": None, "load": 1.5}},
            role_costs_of())
        self.assertIs(
            facts[IMPLEMENTER]["max/claude-sonnet-5-5#high"]["surplus"],
            False)

    def test_each_entry_carries_when_its_pools_window_ends(self):
        self.assertEqual(
            facts_of(self.result, "opencode-go/kimi-k3")["window_end"],
            "2026-10-26T00:00:00Z")
        self.assertIsNone(
            facts_of(self.result, "yubaba/qwen3.8-27b#medium")["window_end"])

    def test_each_entry_carries_its_providers_kind(self):
        self.assertEqual(
            facts_of(self.result, "yubaba/qwen3.8-27b#medium")["kind"],
            "local")
        self.assertEqual(
            facts_of(self.result, "max/claude-sonnet-5-5#medium")["kind"],
            model_chain.ROUTE_KIND)

    def test_a_paid_or_unread_pool_says_nothing_of_a_surplus(self):
        for entry in ("anthropic/claude-sonnet-5-5#medium",
                      "openrouter/deepseek/deepseek-v4-pro"):
            with self.subTest(entry=entry):
                self.assertIsNone(facts_of(self.result, entry)["surplus"])
        pools = pool_changed("Claude week", used_pct=None)
        self.assertIsNone(facts_of(
            plan_of(pools, chains=TIERED, role_costs=role_costs_of()),
            "max/claude-sonnet-5-5#medium")["surplus"])

    def test_every_entry_of_every_chain_has_facts_even_when_blocked(self):
        self.assertEqual(len(self.result["facts"][IMPLEMENTER]), 7)

    def test_a_role_keys_the_cost_to_the_work_it_does(self):
        chains = TIERED + """
[dcfs-reviewer]
models = ["max/claude-sonnet-5-5#medium"]
"""
        result = plan_of(chains=chains, role_costs=role_costs_of() + [dict(
            role="review", model="claude-sonnet-5-5", pool="Claude week",
            unit="pct", steps=2, unmeasured=0, per_step=1.5)])
        self.assertAlmostEqual(facts_of(
            result, "max/claude-sonnet-5-5#medium", "dcfs-reviewer")[
                "per_merge"], 1.5)
        self.assertAlmostEqual(facts_of(
            result, "max/claude-sonnet-5-5#medium")["per_merge"], 6.0)

    def test_a_rules_review_is_costed_as_review_work(self):
        chains = TIERED + """
[dcfs-rules-reviewer]
models = ["max/claude-sonnet-5-5#medium"]
"""
        result = plan_of(chains=chains, role_costs=role_costs_of() + [dict(
            role="review", model="claude-sonnet-5-5", pool="Claude week",
            unit="pct", steps=2, unmeasured=0, per_step=1.5)])
        self.assertAlmostEqual(facts_of(
            result, "max/claude-sonnet-5-5#medium", "dcfs-rules-reviewer")[
                "per_merge"], 1.5)

    def test_without_chains_there_are_no_facts(self):
        result = cost_data.plan(plan_pools(), PLAN_NOW, {}, 5, 1.0, {}, None,
                                None)
        self.assertEqual(result["facts"], {})

    def test_the_facts_are_json(self):
        json.dumps(self.result["facts"])


class ConstantsTest(unittest.TestCase):

    def test_every_chain_role_with_a_work_is_a_role_of_the_chain_file(self):
        self.assertLessEqual(set(cost_data.CHAIN_WORK),
                             set(model_chain.ROLES))
        self.assertLessEqual(set(cost_data.CHAIN_WORK.values()),
                             set(cost_data.ROLES))

    def test_the_picks_price_unit_is_the_price_modules(self):
        # pick_cost cannot import pool_price (which imports it through
        # model_chain), so it names the unit itself.
        self.assertEqual(pick_cost.PRICE_PER_USD, pool_price.UNIT_USD)

    def test_a_role_no_job_role_measures_has_no_cost_and_says_why(self):
        chains = model_chain.Chains(
            {"dcfs-researcher": model_chain.Role(
                ("max/claude-sonnet-5-5#high",), ())}, {})
        facts = cost_data.chain_facts(
            chains, {"Claude week": {"price": 0.5, "unit": "pp per pp",
                                     "reason": None}}, role_costs_of())
        found = facts["dcfs-researcher"]["max/claude-sonnet-5-5#high"]
        self.assertAlmostEqual(found["price"], 0.5)
        self.assertIsNone(found["per_merge"])
        self.assertIn("no job role", found["per_merge_why"])


class TieredPicksTest(unittest.TestCase):
    """The plan's pick is the one `model_chain.py pick` makes: the cheapest
    total among the entries no mark or paused pool blocks."""

    def setUp(self):
        self.result = plan_of(chains=TIERED, role_costs=role_costs_of())
        self.pick = pick_of(self.result, IMPLEMENTER)

    def test_the_least_loss_is_picked_and_a_tie_by_the_window_ending_first(
            self):
        # Max costs 0.5 x 6 = 3 and Go 0 x 3 = 0, but the Claude week's
        # demand leaves half of what is left unspent: neither loses a
        # point (F965). The Go week ends 10-26, before the Claude week
        # (10-27) and the Gemini week (10-31).
        self.assertEqual(self.pick["model"], "opencode-go/kimi-k3")
        self.assertEqual(self.pick["pool"], "OpenCode Go week")
        self.assertEqual(self.pick["cost"], 0.0)

    def test_the_pick_says_why_it_won(self):
        self.assertIn("lowest total", self.pick["why"])

    def test_every_candidate_is_listed_with_its_figures(self):
        rows = {r["entry"]: r for r in self.pick["candidates"]}
        max_row = rows["max/claude-sonnet-5-5#medium"]
        self.assertEqual((max_row["tier"], max_row["pool"]), (0, "Claude week"))
        self.assertAlmostEqual(max_row["price"], 0.5)
        self.assertAlmostEqual(max_row["per_merge"], 6.0)
        self.assertAlmostEqual(max_row["cost"], 3.0)
        self.assertEqual(max_row["loss"], 0.0)
        self.assertEqual(max_row["window_end"], "2026-10-27T00:00:00Z")
        self.assertEqual(max_row["penalty"], 0)
        self.assertAlmostEqual(max_row["total"], 0.0)
        local = rows["yubaba/qwen3.8-27b#medium"]
        self.assertAlmostEqual(local["penalty"], 1.0)
        self.assertAlmostEqual(local["total"], 1.0)

    def test_a_blocked_entry_is_skipped_and_not_a_candidate(self):
        self.assertEqual([k["model"] for k in self.pick["skipped"]],
                         ["anthropic/claude-sonnet-5-5#medium"])
        self.assertNotIn("anthropic/claude-sonnet-5-5#medium",
                         [r["entry"] for r in self.pick["candidates"]])

    def test_a_mark_changes_the_pick_as_it_does_for_pick(self):
        marks = {"opencode-go": {"until": "2026-10-25T00:00:00Z",
                                 "reason": "week used"}}
        result = plan_of(chains=TIERED, role_costs=role_costs_of(),
                         marks=marks)
        # Max's total 0 against the tier-1 entry's 0 + 1.
        self.assertEqual(pick_of(result, IMPLEMENTER)["model"],
                         "max/claude-sonnet-5-5#medium")

    def test_yubaba_stays_first_when_the_paid_pools_are_scarce(self):
        # Main 431. With the subscriptions marked, the local server and
        # NVIDIA's free tier both lose nothing at one tier down; local
        # capacity, which no other user's limit shares, comes first.
        marks = {name: {"until": "2026-10-25T00:00:00Z", "reason": "used"}
                 for name in ("opencode-go", "max", "agy")}
        result = plan_of(chains=TIERED, role_costs=role_costs_of(),
                         marks=marks)
        self.assertEqual(pick_of(result, IMPLEMENTER)["model"],
                         "yubaba/qwen3.8-27b#medium")

    def test_the_price_and_unit_are_the_picked_pools(self):
        self.assertEqual((self.pick["price"], self.pick["unit"]),
                         (0.0, "pp per pp"))

    def test_pick_and_the_plan_choose_alike_from_the_cached_facts(self):
        # The plan section is what the dashboard caches and `pick` reads.
        with tempfile.TemporaryDirectory() as tmp:
            state = os.path.join(tmp, "state.json")
            with open(state, "w", encoding="utf-8") as f:
                json.dump({"generated": "2026-10-24T00:00:00Z", "stale": [],
                           "plan": self.result}, f)
            chains = os.path.join(tmp, "chains.toml")
            with open(chains, "w", encoding="utf-8") as f:
                f.write(TIERED)
            out = io.StringIO()
            code = model_chain.main(
                ["--chains", chains, "--state", os.path.join(tmp, "none"),
                 "--dashboard-state", state, "pick", IMPLEMENTER],
                stdout=out, stderr=io.StringIO(), clock=lambda: PLAN_NOW,
                environ={})
        self.assertEqual(code, 0)
        self.assertEqual(out.getvalue().splitlines()[0], self.pick["model"])


class PlanCommandTest(unittest.TestCase):
    """`cost_model.py plan` over the cost_model and pool_price fixtures: two
    steps merged in the 7 days before NOW, so 2/7 of a step a day, and 18
    points of the Claude week a merged step."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.home = tmp.name
        seed = os.path.join(self.home, "seed.toml")
        with open(seed, "w", encoding="utf-8") as f:
            f.write("")
        patch = mock.patch.object(model_chain, "config_seed", return_value=seed)
        patch.start()
        self.addCleanup(patch.stop)
        self.root = os.path.join(tmp.name, "repo")
        plan = os.path.join(self.root, "docs", "plan")
        os.makedirs(plan)
        shutil.copytree(os.path.join(TESTDATA, "review-findings"),
                        os.path.join(plan, "review-findings"))
        shutil.copy(os.path.join(PLAN_DATA, "README.md"), plan)
        shutil.copytree(os.path.join(TESTDATA, "runs"), os.path.join(
            self.home, ".cache", "dcfs", "foreman-runs"))
        self.dash = os.path.join(self.home, "dash")
        os.makedirs(self.dash)
        for name in ("budget.json", "pools_history.json"):
            shutil.copy(os.path.join(TESTDATA, name), self.dash)
        shutil.copy(os.path.join(TESTDATA, "dispatch-ledger.tsv"),
                    os.path.join(self.dash, "dispatch_ledger.tsv"))
        shutil.copy(os.path.join(PLAN_DATA, "state.json"), self.dash)
        self.chains = os.path.join(self.home, "model_chains.toml")
        with open(self.chains, "w", encoding="utf-8") as f:
            f.write(CHAINS)
        self.environ = {"HOME": self.home, "DCFS_DASHBOARD_DIR": self.dash,
                        "DCFS_MODEL_CHAINS": self.chains}

    def run_main(self, *argv):
        out, err = io.StringIO(), io.StringIO()
        code = cost_model.main(["plan", "--root", self.root, *argv],
                               stdout=out, stderr=err, environ=self.environ,
                               clock=lambda: PLAN_NOW)
        return code, out.getvalue(), err.getvalue()

    def test_the_plan_follows_the_ledger_the_queue_and_the_meters(self):
        code, out, err = self.run_main("--json")
        self.assertEqual((code, err), (0, ""))
        result = json.loads(out)
        self.assertEqual(result["forecast"]["queue_steps"], 5)
        self.assertAlmostEqual(result["forecast"]["merge_rate"], 2 / 7)
        claude = plan_pool(result, "Claude week")
        # 2/7 of a step a day for 3 days, 18 points each.
        self.assertAlmostEqual(claude["demand_pct"], 2 / 7 * 3 * 18)
        self.assertAlmostEqual(claude["forecast_pct"], 40 + 2 / 7 * 3 * 18)
        # budget.json holds the Claude week's readings: 40% on 10-22.
        self.assertIn({"when": "2026-10-22T00:00:00Z", "used_pct": 40},
                      claude["spent"])
        self.assertEqual(pick_of(result, "clerk")["pool"],
                         cost_data.UNPOOLED)

    def test_the_default_output_is_the_text_view(self):
        code, out, _ = self.run_main()
        self.assertEqual(code, 0)
        line = next(line for line in out.splitlines()
                    if line.lstrip().startswith("Claude week"))
        self.assertIn("open", line)
        self.assertIn("remaining 60%", line)
        self.assertIn("free 60%", line)
        self.assertIn("dcfs-mechanical", out)
        self.assertIn("chain order", out)

    def test_the_meters_are_read_once_for_the_demand_and_the_pools(self):
        with mock.patch.object(dashboard, "week_readings",
                               wraps=dashboard.week_readings) as spy:
            code, _, err = self.run_main("--json")
        self.assertEqual((code, err), (0, ""))
        self.assertEqual(spy.call_count, 1)

    def test_without_a_state_file_it_says_to_refresh(self):
        os.remove(os.path.join(self.dash, "state.json"))
        code, out, err = self.run_main()
        self.assertEqual(code, 2)
        self.assertIn("dashboard.py refresh", err)
        self.assertEqual(out, "")

    def test_a_chain_file_that_cannot_be_read_is_a_usage_error(self):
        os.remove(self.chains)
        code, out, err = self.run_main()
        self.assertEqual(code, 2)
        self.assertIn("model_chains.toml", err)
        self.assertEqual(out, "")

    def test_a_days_count_that_is_not_positive_is_a_usage_error(self):
        code, _, err = self.run_main("--days", "-1")
        self.assertEqual(code, 2)
        self.assertIn("--days", err)


class OrchestratorTest(unittest.TestCase):
    """The orchestrator's own Claude sessions, logged by the Stop hook.

    The fixture's Claude plan rows are 2,000,000 tokens in the week that
    ends 2026-10-23T08:00Z, where the meter peaked at 40%: 20% per million.
    An orchestrator row of 2,000,000 tokens in that week makes it 4,000,000
    tokens and 10% per million.
    """

    def with_orchestrator(self):
        row = ledger_row(
            id="orch-abcd1234-20261020", dispatched="2026-10-20T10:00:00Z",
            step="orchestrator", task_class="orchestrator",
            agent="orchestrator", model="claude-opus-5-5",
            tokens="2000000",
            notes="orchestrator session=abcd1234; day=2026-10-20")
        return build(ledger=base.parse_ledger(
            read("dispatch-ledger.tsv")) + [row])

    def test_the_orchestrator_is_a_role_of_its_own(self):
        cell_ = cell(self.with_orchestrator(), "orchestrator",
                     "claude-opus-5-5")
        self.assertEqual(cell_["jobs"], 1)
        self.assertEqual(cell_["outcomes"], {})
        self.assertIn("orchestrator", cost_data.OTHER_ROLES)

    def test_its_tokens_are_a_share_of_the_claude_week(self):
        data = self.with_orchestrator()
        orchestrator = cell(data, "orchestrator", "claude-opus-5-5")
        self.assertAlmostEqual(
            orchestrator["pools"][quota_share.CLAUDE_WEEK]["pct"], 20.0)

    def test_the_work_it_shares_the_week_with_costs_less_of_it(self):
        # 200,000 tokens of 25.2's fix work: 4.0% of the week alone, 2.0%
        # now that the orchestrator's tokens are counted.
        fix = cell(self.with_orchestrator(), "fix", "claude-sonnet-5-5")
        self.assertAlmostEqual(
            fix["pools"][quota_share.CLAUDE_WEEK]["pct"], 2.0)

    def test_it_is_not_a_merged_step(self):
        data = self.with_orchestrator()
        self.assertEqual(data["per_merged_step"]["steps"], ["25.1", "25.2"])


if __name__ == "__main__":
    unittest.main()
