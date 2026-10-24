# SPDX-License-Identifier: MIT
"""Tests for cost_model data: what each role and model costs and delivers.

The fixture is testdata/cost_model/. Its Claude week resets
2026-10-30T08:00Z and every ledger row of the Claude plan falls in the week
that ends 2026-10-23T08:00Z, where the meter peaked at 40% over 2,000,000
tokens: 20% per million. Its Gemini week resets 2026-10-24T03:07:32Z and
peaked at 30% over 2,000,000 tokens: 15% per million. Every figure below is
worked out from those by hand.
"""

import io
import json
import os
import shutil
import tempfile
import unittest

import cost_model
import dashboard
import quota_share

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


def build(**kwargs):
    args = dict(
        ledger=dashboard.parse_ledger(read("dispatch-ledger.tsv")),
        findings=dashboard.parse_findings(read("review-findings.tsv")),
        runs=fixture_runs(), readings=fixture_readings(),
        merged=STEPS_MERGED)
    args.update(kwargs)
    return cost_model.build(**args)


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

    def test_a_pool_no_merged_step_drew_has_no_mean(self):
        pools = build(since="2026-10-10")["per_merged_step"]["pools"]
        self.assertNotIn("paid:anthropic", pools)


class TextTest(unittest.TestCase):

    def test_the_table_has_a_row_per_role_and_model(self):
        text = cost_model.render_text(build(since="2026-10-10"))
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
        text = cost_model.render_text(build())
        clerk = next(line for line in text.splitlines()
                     if line.startswith("clerk"))
        self.assertIn("0.05", clerk)
        worker = next(line for line in text.splitlines()
                      if line.startswith("worker")
                      and "claude-sonnet-5-5" in line)
        self.assertIn("unmeasured", worker)

    def test_an_alias_row_says_the_model_is_only_requested(self):
        text = cost_model.render_text(build())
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
        for name in ("dispatch-ledger.tsv", "review-findings.tsv"):
            shutil.copy(os.path.join(TESTDATA, name), plan)
        shutil.copytree(os.path.join(TESTDATA, "runs"), os.path.join(
            self.home, ".cache", "dcfs", "foreman-runs"))
        self.dash = os.path.join(self.home, "dash")
        os.makedirs(self.dash)
        for name in ("budget.json", "pools_history.json"):
            shutil.copy(os.path.join(TESTDATA, name), self.dash)
        self.environ = {"HOME": self.home, "DCFS_DASHBOARD_DIR": self.dash}

    def run_main(self, *argv):
        out, err = io.StringIO(), io.StringIO()
        code = cost_model.main(["data", "--root", self.root, *argv],
                               stdout=out, stderr=err, environ=self.environ)
        return code, out.getvalue(), err.getvalue()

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
        os.remove(os.path.join(self.root, "docs", "plan",
                               "dispatch-ledger.tsv"))
        code, out, err = self.run_main()
        self.assertEqual(code, 2)
        self.assertIn("dispatch-ledger.tsv", err)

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
        path = os.path.join(self.root, "docs", "plan", "dispatch-ledger.tsv")
        with open(path, "a", encoding="utf-8") as f:
            f.write("only\ttwo fields\n")
        code, out, _ = self.run_main("--json")
        self.assertEqual(code, 0)
        self.assertTrue(any("2 fields" in note
                            for note in json.loads(out)["notes"]))

    def test_unreadable_meters_leave_every_percent_unmeasured(self):
        with open(os.path.join(self.dash, "quota.json"), "w",
                  encoding="utf-8") as f:
            f.write("{")
        code, out, _ = self.run_main("--json")
        self.assertEqual(code, 0)
        data = json.loads(out)
        self.assertTrue(any("quota readings could not be read" in note
                            for note in data["notes"]))
        for c in data["cells"]:
            for pool in c["pools"].values():
                self.assertIsNone(pool["pct"])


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

    def test_a_row_without_a_model_has_a_name_for_the_gap(self):
        self.assertEqual(
            self.roles(ledger_row(id="1", agent="dcfs-mechanical")),
            {("worker", dashboard.NO_MODEL)})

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
                ("", dashboard.NO_MODEL)):
            self.assertEqual(cost_model.finding_model(column), model, column)

    def test_a_model_is_its_pool_or_the_provider_that_bills_it(self):
        for agent, model, label in (
                ("claude-cli", "claude-sonnet-5-5", quota_share.CLAUDE_WEEK),
                ("dcfs-reviewer", "google/gemini-4-argon#high",
                 "paid:google"),
                ("dcfs-mechanical", "anthropic/claude-haiku-5-5#low",
                 "paid:anthropic"),
                ("dcfs-mechanical", "yubaba/qwen3.8-27b#medium", "unpooled"),
                ("dcfs-mechanical", "", "unpooled")):
            self.assertEqual(cost_model.pool_label(agent, model), label,
                             model)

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
        lines = cost_model.render_text(data).splitlines()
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
        text = cost_model.tokens_text({
            "total": 100, "input": 10, "output": None, "cache_read": 60,
            "cache_creation": None})
        self.assertEqual(text, "100 (10/?/60)")


if __name__ == "__main__":
    unittest.main()
