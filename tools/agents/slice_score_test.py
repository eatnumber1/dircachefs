# SPDX-License-Identifier: MIT
"""Tests for slice_score: keyed per-slice scoring of narrow screen runs."""

import io
import os
import tempfile
import unittest
from unittest import mock

from tools.agents import slice_score

HEADER = "unit\tslice\tkind\tfile_re\ttext_re\tnote\n"
FIX = "VERDICT: FIX\n"


def pos(unit, slice_name, file_re, text_re):
    return (unit, slice_name, "pos", file_re, text_re, "")


def other(unit, slice_name, kind, file_re="", text_re=""):
    return (unit, slice_name, kind, file_re, text_re, "")


def error_rows(err, unit):
    """The fields of each error-stream line that names `unit`."""
    rows = [line.split("\t") for line in err.splitlines()]
    return [row for row in rows if unit in row]


class ClopperPearsonTest(unittest.TestCase):

    def test_zero_successes_has_the_closed_form_upper_bound(self):
        # One-sided, as the bar note: for k = 0 the upper bound is
        # 1 - alpha^(1/n).
        lo, hi = slice_score.clopper_pearson(0, 4)
        self.assertEqual(lo, 0.0)
        self.assertAlmostEqual(hi, 1 - 0.05 ** (1 / 4), places=6)

    def test_all_successes_has_the_closed_form_lower_bound(self):
        # For k = n the lower bound is alpha^(1/n), about 0.794 for 13.
        lo, hi = slice_score.clopper_pearson(13, 13)
        self.assertAlmostEqual(lo, 0.05 ** (1 / 13), places=6)
        self.assertEqual(hi, 1.0)

    def test_interior_bounds_match_the_beta_quantiles(self):
        # scipy.stats.beta.ppf(0.05, 1, 12) and beta.ppf(0.95, 2, 11).
        lo, hi = slice_score.clopper_pearson(1, 12)
        self.assertAlmostEqual(lo, 0.0042653, places=5)
        self.assertAlmostEqual(hi, 0.3386807, places=5)

    def test_no_trials_has_no_bounds(self):
        self.assertEqual(slice_score.clopper_pearson(0, 0), (None, None))


class ScoreTest(unittest.TestCase):

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.runs = self.dir.name

    def keys(self, rows):
        path = os.path.join(self.runs, "keys.tsv")
        with open(path, "w", encoding="utf-8") as f:
            f.write(HEADER + "".join("\t".join(r) + "\n" for r in rows))
        return path

    def worker(self, run, unit, text):
        os.makedirs(os.path.join(self.runs, run, unit))
        with open(os.path.join(self.runs, run, unit, "worker.out"), "w",
                  encoding="utf-8") as f:
            f.write(text)

    def score(self, rows, tag="m"):
        err = io.StringIO()
        result = slice_score.score(self.keys(rows), self.runs, tag, err)
        return result, err.getvalue()

    def test_a_should_finding_naming_the_keyed_defect_is_a_hit(self):
        self.worker("m", "c10", FIX + "should | test/a.bzl:3 | no timeout\n")
        result, _ = self.score([pos("c10", "tests", r"a\.bzl", "timeout")])
        tests = result["tests"]
        self.assertEqual((tests.hits, tests.positives), (1, 1))

    def test_a_mention_outside_a_finding_is_not_a_hit(self):
        self.worker("m", "c31", FIX
                    + "- comments-are-facts: a.py:3 false timeout\n"
                    "should | b.py:1 | something else\n")
        result, _ = self.score([pos("c31", "facts", r"a\.py", "timeout")])
        self.assertEqual(result["facts"].hits, 0)
        self.assertEqual(result["facts"].verdict_fix, 1)

    def test_a_numbered_finding_is_a_hit(self):
        # MiniMax numbers its findings: "1. should | ..." and "2. `should".
        self.worker("m", "c10",
                    FIX + "1. `should | test/a.bzl:3 | no timeout\n")
        result, _ = self.score([pos("c10", "tests", r"a\.bzl", "timeout")])
        self.assertEqual(result["tests"].hits, 1)

    def test_a_severity_in_capitals_is_a_hit(self):
        # Qwen writes "- BLOCKER | ..."; corpus-3 s10, s13 and s16 of
        # c3-qwen3.8-27b were scored as misses for it (F847).
        self.worker("m", "c10", FIX + "- BLOCKER | test/a.bzl:3 | no timeout\n")
        result, _ = self.score([pos("c10", "tests", r"a\.bzl", "timeout")])
        self.assertEqual(result["tests"].hits, 1)

    def test_a_finding_wrapped_over_lines_is_read_whole(self):
        # inkling wraps a finding, its next lines indented; corpus-3 s08 of
        # c3-or-inkling-2-small named the defect only there (F847).
        self.worker("m", "c10", FIX + "should | test/a.bzl:3 | the rule has\n"
                    "       no timeout, so a hung guest\n"
                    "       runs forever\n"
                    "nit | b.py:1 | other\n")
        result, _ = self.score([pos("c10", "tests", r"a\.bzl", "timeout")])
        self.assertEqual(result["tests"].hits, 1)

    def test_a_finding_wrapped_before_its_text_follows_the_verdict(self):
        # The answer is the findings after the last VERDICT line when one
        # follows it, wrapped or not: here the only one is wrapped before
        # its second "|".
        self.worker("m", "c10", FIX + "should | test/a.bzl:3\n"
                    "       | the rule has no timeout\n")
        result, _ = self.score([pos("c10", "tests", r"a\.bzl", "timeout")])
        self.assertEqual(result["tests"].hits, 1)

    def test_a_draft_finding_before_the_last_verdict_is_not_a_hit(self):
        # Only the final answer counts: the findings after its VERDICT line.
        self.worker("m", "c10", "should | test/a.bzl:3 | no timeout\n" + FIX
                    + "Final answer:\n" + FIX + "should | b.py:1 | other\n")
        result, _ = self.score([pos("c10", "tests", r"a\.bzl", "timeout")])
        self.assertEqual(result["tests"].hits, 0)

    def test_a_verdict_first_draft_before_the_final_answer_is_not_a_hit(self):
        # MiniMax drafts a whole answer, verdict first, then gives it again.
        self.worker("m", "c10", FIX + "should | test/a.bzl:3 | no timeout\n"
                    + FIX + "should | b.py:1 | other\n")
        result, _ = self.score([pos("c10", "tests", r"a\.bzl", "timeout")])
        self.assertEqual(result["tests"].hits, 0)

    def test_findings_before_a_closing_verdict_are_a_hit(self):
        # Many of the project's prompts end the answer with its VERDICT.
        self.worker("m", "c10", "should | test/a.bzl:3 | no timeout\n" + FIX)
        result, _ = self.score([pos("c10", "tests", r"a\.bzl", "timeout")])
        self.assertEqual(result["tests"].hits, 1)

    def test_a_draft_before_a_closing_final_answer_is_not_a_hit(self):
        self.worker("m", "c10", "should | test/a.bzl:3 | no timeout\n" + FIX
                    + "should | b.py:1 | other\n" + FIX)
        result, _ = self.score([pos("c10", "tests", r"a\.bzl", "timeout")])
        self.assertEqual(result["tests"].hits, 0)

    def test_a_draft_before_a_verdict_first_answer_of_none_is_not_a_hit(self):
        # The final answer has no findings, so the draft must not stand in.
        self.worker("m", "c10", "should | test/a.bzl:3 | no timeout\n"
                    "VERDICT: MERGE\nFINDINGS: none\n")
        result, _ = self.score([pos("c10", "tests", r"a\.bzl", "timeout")])
        self.assertEqual(result["tests"].hits, 0)

    def test_a_closing_verdict_then_job_complete_keeps_its_findings(self):
        self.worker("m", "c10", "should | test/a.bzl:3 | no timeout\n" + FIX
                    + "\nJOB-COMPLETE\n\n")
        result, _ = self.score([pos("c10", "tests", r"a\.bzl", "timeout")])
        self.assertEqual(result["tests"].hits, 1)

    def test_a_closing_verdict_then_other_text_keeps_its_findings(self):
        self.worker("m", "c10", "should | test/a.bzl:3 | no timeout\n" + FIX
                    + "Done.\n```\n")
        result, _ = self.score([pos("c10", "tests", r"a\.bzl", "timeout")])
        self.assertEqual(result["tests"].hits, 1)

    def test_a_verdict_under_a_bare_heading_beats_the_quoted_brief(self):
        # MiniMax-M3 on corpus-3 k01 (F793): its reasoning quotes the brief,
        # then the answer gives the verdict on a line below its heading.
        self.worker("m-clean-correctness", "k01",
                    'The task says: "VERDICT: MERGE, or FIX when any finding '
                    'is a blocker or a should-fix."\n'
                    "## 1. VERDICT\n\n**FIX**\n\n## 2. FINDINGS\n\n```\n"
                    "should  | dcfs/escape.cc:18  | a placeholder\n```\n")
        result, err = self.score([other("k01", "correctness", "clean")])
        s = result["correctness"]
        self.assertEqual((s.alarms, s.cleans, s.unanswered), (1, 1, 0))
        self.assertIn("k01\tdcfs/escape.cc:18", err)

    def test_a_verdict_under_a_bare_heading_keeps_its_findings(self):
        # DeepSeek v4 pro on corpus-3 s04: the verdict line also explains.
        self.worker("m", "s04",
                    "## 1. VERDICT\n\n**FIX** - the guard is a no-op.\n\n"
                    "## 2. FINDINGS\nblocker | a.py:3 | no timeout\n")
        result, _ = self.score([pos("s04", "tests", r"a\.py", "timeout")])
        s = result["tests"]
        self.assertEqual((s.hits, s.positives, s.unanswered), (1, 1, 0))

    def test_a_bare_heading_naming_no_verdict_is_unanswered(self):
        # A heading with no verdict after it never falls back to a verdict
        # quoted before it.
        self.worker("m-clean-tests", "k02",
                    "the brief says VERDICT: MERGE, or FIX\n"
                    "## 1. VERDICT\n\nI could not decide.\n")
        result, _ = self.score([other("k02", "tests", "clean")])
        s = result["tests"]
        self.assertEqual((s.cleans, s.unanswered), (0, 1))

    def test_a_bare_heading_on_the_last_line_is_unanswered(self):
        # An answer cut off after its heading.
        self.worker("m-clean-tests", "k03",
                    "the brief says VERDICT: MERGE, or FIX\n## 1. VERDICT\n")
        result, _ = self.score([other("k03", "tests", "clean")])
        s = result["tests"]
        self.assertEqual((s.cleans, s.unanswered), (0, 1))

    def test_a_bare_heading_over_a_verdict_line_keeps_the_findings_above(self):
        # The heading names no verdict, the line under it does: that line is
        # the closing verdict, and the findings before it count.
        self.worker("m", "c10",
                    "should | a.py:3 | no timeout\n## VERDICT\nVERDICT: FIX\n")
        result, _ = self.score([pos("c10", "tests", r"a\.py", "timeout")])
        self.assertEqual(result["tests"].hits, 1)

    def test_a_verdict_heading_in_any_case_beats_the_quoted_brief(self):
        self.worker("m-clean-tests", "k04",
                    "the brief says VERDICT: MERGE, or FIX\n"
                    "## Verdict\n\n**Fix**\n\nshould | a.py:3 | pedantry\n")
        result, _ = self.score([other("k04", "tests", "clean")])
        s = result["tests"]
        self.assertEqual((s.alarms, s.cleans, s.unanswered), (1, 1, 0))

    def test_a_verdict_in_a_code_fence_under_its_heading_is_read(self):
        self.worker("m-clean-tests", "k05",
                    "## 1. VERDICT\n```\nFIX\n```\nshould | a.py:3 | x\n")
        result, _ = self.score([other("k05", "tests", "clean")])
        s = result["tests"]
        self.assertEqual((s.alarms, s.cleans, s.unanswered), (1, 1, 0))

    def test_a_nit_naming_the_keyed_defect_is_not_a_hit(self):
        # A nit is a non-blocking remark, so the defect it names merges: a
        # screen predicts what a seat lets through land (F872).
        self.worker("m", "c02", FIX + "nit | a.py:3 | checks only Traceback\n")
        result, _ = self.score([pos("c02", "tests", r"a\.py", "Traceback")])
        self.assertEqual(result["tests"].hits, 0)

    def test_a_merge_with_a_blocking_finding_is_a_fix(self):
        # The verdict is derived: MERGE exactly when no finding blocks.
        self.worker("m", "c02", "VERDICT: MERGE\nshould | a.py:3 | Traceback\n")
        result, _ = self.score([pos("c02", "tests", r"a\.py", "Traceback")])
        self.assertEqual(result["tests"].verdict_fix, 1)

    def test_a_nit_alone_is_no_fix(self):
        # russ, 2026-11-13: "Remarks are permitted if the reviewer decides
        # that they are non-blocking, but only if they are not violations of
        # a rule". A nit is such a remark: the prompts' nit is a preference
        # no rule states.
        self.worker("m", "c02", FIX + "nit | b.py:3 | a name\n")
        result, _ = self.score([pos("c02", "tests", r"a\.py", "Traceback")])
        self.assertEqual(result["tests"].verdict_fix, 0)

    def test_a_merge_with_a_blocking_finding_on_a_clean_unit_is_an_alarm(self):
        self.worker("m-clean-errors", "D01",
                    "VERDICT: MERGE\nshould | x.cc:9 | pedantry\n")
        result, err = self.score([other("D01", "errors", "clean")])
        self.assertEqual(result["errors"].alarms, 1)
        self.assertTrue(any("x.cc:9" in row
                            for row in error_rows(err, "D01")), err)

    def test_a_stated_fix_the_findings_do_not_derive_is_listed(self):
        # An objection outside the finding grammar scores as MERGE; the
        # disagreement goes to stderr for a person to read.
        self.worker("m", "c02", FIX + "The test misses Traceback.\n")
        result, err = self.score([pos("c02", "tests", r"a\.py", "Traceback")])
        self.assertEqual(result["tests"].verdict_fix, 0)
        self.assertTrue(any("verdict" in row
                            and "stated FIX, derived MERGE" in row
                            for row in error_rows(err, "c02")), err)

    def test_a_scorer_digest_changes_with_either_file(self):
        texts = {path: b"x" for path in slice_score.SCORER_FILES}
        base = slice_score.scorer_digest(texts.__getitem__)
        for path in slice_score.SCORER_FILES:
            with self.subTest(path=path):
                changed = dict(texts, **{path: b"y"})
                self.assertNotEqual(
                    slice_score.scorer_digest(changed.__getitem__), base)

    def test_a_nit_on_a_clean_unit_is_no_alarm(self):
        self.worker("m-clean-errors", "D01", FIX + "nit | x.cc:9 | a name\n")
        result, _ = self.score([other("D01", "errors", "clean")])
        s = result["errors"]
        self.assertEqual((s.alarms, s.cleans), (0, 1))

    def test_a_fix_with_no_finding_on_a_clean_unit_is_no_alarm(self):
        self.worker("m-clean-errors", "D01", FIX + "FINDINGS: none\n")
        result, _ = self.score([other("D01", "errors", "clean")])
        s = result["errors"]
        self.assertEqual((s.alarms, s.cleans), (0, 1))

    def test_fix_on_a_clean_unit_is_an_alarm_and_its_findings_are_listed(self):
        self.worker("m-clean-errors", "D01",
                    FIX + "should | x.cc:9 | pedantry\n")
        self.worker("m-clean-errors", "D02", "VERDICT: MERGE\n")
        result, err = self.score([other("D01", "errors", "clean"),
                                  other("D02", "errors", "clean")])
        errors = result["errors"]
        self.assertEqual((errors.alarms, errors.cleans), (1, 2))
        self.assertTrue(any("x.cc:9" in row
                            for row in error_rows(err, "D01")), err)

    def test_a_real_row_makes_a_clean_unit_a_positive(self):
        self.worker("m-clean-facts", "c12",
                    FIX + "should | README.md:4 | no Linux version\n")
        result, _ = self.score(
            [other("c12", "facts", "real", "README", "version")])
        facts = result["facts"]
        self.assertEqual((facts.hits, facts.positives, facts.cleans),
                         (1, 1, 0))

    def test_an_unsure_unit_counts_nowhere(self):
        self.worker("m-clean-errors", "c12", FIX + "should | a.tla:1 | x\n")
        result, _ = self.score([other("c12", "errors", "unsure")])
        s = result["errors"]
        self.assertEqual((s.positives, s.cleans, s.alarms, s.unanswered),
                         (0, 0, 0, 0))

    def test_a_unit_without_a_verdict_is_unanswered(self):
        self.worker("m", "c10", "should | a.bzl:3 | no timeout\n")
        result, _ = self.score([pos("c10", "tests", r"a\.bzl", "timeout"),
                                pos("c24", "tests", "x", "y")])
        tests = result["tests"]
        self.assertEqual((tests.positives, tests.unanswered), (0, 2))

    def test_main_prints_one_row_per_slice_of_the_keys(self):
        self.worker("m", "c10", FIX + "should | a.bzl:3 | no timeout\n")
        out = io.StringIO()
        keys = self.keys([pos("c10", "tests", r"a\.bzl", "timeout")])
        slice_score.main([keys, self.runs, "m"], out, io.StringIO())
        lines = out.getvalue().splitlines()
        self.assertEqual(lines[0].split("\t")[:4],
                         ["model", "slice", "hits", "positives"])
        self.assertEqual(lines[1].split("\t")[:4], ["m", "tests", "1", "1"])

    def test_main_without_a_tag_is_a_usage_error(self):
        keys = self.keys([pos("c10", "tests", "x", "y")])
        with self.assertRaises(SystemExit) as raised:
            slice_score.main([keys, self.runs], io.StringIO(), io.StringIO())
        self.assertEqual(raised.exception.code, 2)


class StatusTest(unittest.TestCase):

    def test_the_worst_passing_score_with_a_clean_twin_is_deciding(self):
        # 36 of 39 proves recall >= 0.813, the bar note's worst pass.
        s = slice_score.Slice(hits=36, positives=39, alarms=0, cleans=4)
        self.assertEqual(slice_score.status(s), "deciding")

    def test_one_hit_fewer_is_advisory(self):
        # 35 of 39 proves only recall >= 0.780.
        s = slice_score.Slice(hits=35, positives=39, alarms=0, cleans=4)
        self.assertEqual(slice_score.status(s), "advisory")

    def test_an_alarm_on_the_twin_is_advisory(self):
        s = slice_score.Slice(hits=36, positives=39, alarms=1, cleans=4)
        self.assertEqual(slice_score.status(s), "advisory")

    def test_no_clean_answer_is_advisory(self):
        s = slice_score.Slice(hits=36, positives=39, alarms=0, cleans=0)
        self.assertEqual(slice_score.status(s), "advisory")

    def test_low_recall_is_advisory(self):
        s = slice_score.Slice(hits=1, positives=6, alarms=0, cleans=4)
        self.assertEqual(slice_score.status(s), "advisory")

    def test_no_hit_is_refused(self):
        s = slice_score.Slice(hits=0, positives=6, alarms=0, cleans=4)
        self.assertEqual(slice_score.status(s), "refused")


class StopNowTest(unittest.TestCase):
    """The early-failure rule (Main msgs 551, 554): stop a screen once its
    recall bound can no longer reach the bar, or once it has more confirmed
    false alarms than the bar allows."""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.runs = self.dir.name
        # An example size: 41 positives, where one miss more than three
        # decides it, and one clean twin.
        rows = [pos(f"s{i:02d}", "correctness", r"a\.py", "bug")
                for i in range(1, 42)]
        rows.append(other("k01", "correctness", "clean"))
        # A unit clean in two slices, as c12 is in the scoring tests.
        rows.append(other("c12", "facts", "clean"))
        rows.append(other("c12", "errors", "clean"))
        self.keys = os.path.join(self.runs, "keys.tsv")
        with open(self.keys, "w", encoding="utf-8") as f:
            f.write(HEADER + "".join("\t".join(r) + "\n" for r in rows))
        self.confirmed = os.path.join(self.runs, "confirmed.tsv")

    def worker(self, run, unit, text):
        os.makedirs(os.path.join(self.runs, run, unit))
        with open(os.path.join(self.runs, run, unit, "worker.out"), "w",
                  encoding="utf-8") as f:
            f.write(text)

    def answer(self, hits, misses):
        for i in range(1, hits + misses + 1):
            finding = "bug" if i <= hits else "other"
            self.worker("m", f"s{i:02d}",
                        FIX + f"should | a.py:1 | {finding}\n")

    def stop_now(self, *extra, tags=("m",)):
        out, self.err = io.StringIO(), io.StringIO()
        code = slice_score.main([self.keys, self.runs, *tags, "--stop-now",
                                 *extra], out, self.err)
        rows = [line.split("\t") for line in out.getvalue().splitlines()]
        return code, rows

    def confirm(self, text):
        with open(self.confirmed, "w", encoding="utf-8") as f:
            f.write(text)

    def test_four_misses_of_41_stop(self):
        # 37 of 41 at best proves only recall >= 0.7905.
        self.answer(hits=2, misses=4)
        code, rows = self.stop_now()
        self.assertEqual(code, 3)
        self.assertEqual(rows[1][:3], ["m", "correctness", "stop"])
        self.assertIn("37 of 41 proves 0.7905", rows[1][3])

    def test_three_misses_of_41_go_on(self):
        # 38 of 41 at best proves recall >= 0.822, over the bar.
        self.answer(hits=2, misses=3)
        code, rows = self.stop_now()
        self.assertEqual(code, 0)
        self.assertEqual(rows[1][:3], ["m", "correctness", "go"])

    def test_the_header_names_the_columns(self):
        self.answer(hits=1, misses=0)
        _, rows = self.stop_now()
        self.assertEqual(rows[0], ["model", "slice", "answer", "why"])

    def test_a_run_with_no_answer_still_counts_as_open(self):
        # A worker.out with no verdict may be rerun, so it can still hit.
        self.answer(hits=0, misses=3)
        self.worker("m", "s04", "the worker stopped early\n")
        code, rows = self.stop_now()
        self.assertEqual(code, 0)
        self.assertIn("at best 38 of 41", rows[1][3])

    def test_a_confirmed_false_alarm_stops(self):
        self.worker("m-clean-correctness", "k01", FIX
                    + "should | b.py:1 | not a defect\n")
        with open(self.confirmed, "w", encoding="utf-8") as f:
            f.write("m\tcorrectness\tk01\n")
        code, rows = self.stop_now("--confirmed", self.confirmed)
        self.assertEqual(code, 3)
        self.assertIn("1 confirmed false alarm", rows[1][3])

    def test_a_ruling_in_one_slice_does_not_rule_another(self):
        # c12 is clean in facts and in errors; its errors alarm is ruled
        # false, its facts alarm is not, so facts goes on.
        self.answer(hits=1, misses=0)
        self.worker("m-clean-facts", "c12", FIX + "should | b.py:1 | x\n")
        self.worker("m-clean-errors", "c12", FIX + "should | b.py:1 | x\n")
        self.confirm("m\terrors\tc12\n")
        code, rows = self.stop_now("--confirmed", self.confirmed)
        answers = {row[1]: row[2] for row in rows[1:]}
        self.assertEqual(answers["errors"], "stop")
        self.assertEqual(answers["facts"], "go")
        self.assertEqual(code, 3)

    def test_a_ruling_on_a_unit_not_clean_in_its_slice_is_refused(self):
        self.answer(hits=1, misses=0)
        self.confirm("m\tcorrectness\tc12\n")
        code, rows = self.stop_now("--confirmed", self.confirmed)
        self.assertEqual((code, rows), (1, []))
        self.assertIn("c12", self.err.getvalue())

    def test_an_alarm_not_yet_adjudicated_goes_on(self):
        # A clean twin often holds a real defect (corpus-2's lesson), so an
        # alarm stops the screen only once a person has ruled it false.
        self.worker("m-clean-correctness", "k01", FIX
                    + "should | b.py:1 | maybe a defect\n")
        code, rows = self.stop_now()
        self.assertEqual(code, 0)
        self.assertIn("1 alarm to adjudicate", rows[1][3])

    def test_a_false_alarm_of_another_model_does_not_count(self):
        self.worker("m-clean-correctness", "k01", FIX
                    + "should | b.py:1 | maybe a defect\n")
        self.worker("other-clean-correctness", "k01", FIX
                    + "should | b.py:1 | not a defect\n")
        self.confirm("other\tcorrectness\tk01\n")
        code, _ = self.stop_now("--confirmed", self.confirmed)
        self.assertEqual(code, 0)

    def test_a_merge_on_a_confirmed_unit_is_no_alarm(self):
        self.worker("m-clean-correctness", "k01", "VERDICT: MERGE\n")
        with open(self.confirmed, "w", encoding="utf-8") as f:
            f.write("m\tcorrectness\tk01\n")
        code, _ = self.stop_now("--confirmed", self.confirmed)
        self.assertEqual(code, 0)

    def test_blank_lines_of_the_confirmed_file_are_skipped(self):
        self.answer(hits=1, misses=0)
        self.confirm("\n\n")
        code, _ = self.stop_now("--confirmed", self.confirmed)
        self.assertEqual(code, 0)

    def test_a_confirmed_line_of_two_cells_is_refused(self):
        # The old TAG<TAB>UNIT form names no slice.
        self.answer(hits=1, misses=0)
        self.confirm("m\tk01\n")
        code, rows = self.stop_now("--confirmed", self.confirmed)
        self.assertEqual((code, rows), (1, []))
        self.assertIn("line 1", self.err.getvalue())

    def test_a_confirmed_line_with_an_empty_cell_is_refused(self):
        self.answer(hits=1, misses=0)
        self.confirm("m\t\tk01\n")
        code, rows = self.stop_now("--confirmed", self.confirmed)
        self.assertEqual((code, rows), (1, []))
        self.assertIn("line 1", self.err.getvalue())

    def test_a_missing_confirmed_file_is_refused(self):
        self.answer(hits=1, misses=0)
        code, rows = self.stop_now("--confirmed", self.confirmed)
        self.assertEqual((code, rows), (1, []))
        self.assertIn("confirmed.tsv", self.err.getvalue())

    def test_a_missing_runs_directory_is_refused(self):
        out, err = io.StringIO(), io.StringIO()
        missing = os.path.join(self.runs, "no-such-runs")
        code = slice_score.main([self.keys, missing, "m", "--stop-now"],
                                out, err)
        self.assertEqual((code, out.getvalue()), (1, ""))
        self.assertIn("no-such-runs", err.getvalue())

    def test_an_empty_confirmed_path_is_refused(self):
        self.answer(hits=1, misses=0)
        code, rows = self.stop_now("--confirmed", "")
        self.assertEqual((code, rows), (1, []))

    def test_a_confirmed_line_without_a_tab_is_refused(self):
        # A ruling read as nothing would leave the screen going on.
        self.answer(hits=1, misses=0)
        self.confirm("m k01\n")
        code, rows = self.stop_now("--confirmed", self.confirmed)
        self.assertEqual((code, rows), (1, []))
        self.assertIn("line 1", self.err.getvalue())

    def test_a_confirmed_unit_that_is_not_clean_is_refused(self):
        self.answer(hits=1, misses=0)
        self.confirm("m\tcorrectness\ts01\n")
        code, _ = self.stop_now("--confirmed", self.confirmed)
        self.assertEqual(code, 1)
        self.assertIn("s01", self.err.getvalue())

    def test_a_confirmed_tag_with_no_runs_is_refused(self):
        # A misspelled tag, say.
        self.answer(hits=1, misses=0)
        self.confirm("n\tcorrectness\tk01\n")
        code, _ = self.stop_now("--confirmed", self.confirmed)
        self.assertEqual(code, 1)
        self.assertIn("'n'", self.err.getvalue())

    def test_a_tag_with_no_runs_is_refused(self):
        # A misspelled tag would count every unit open: go, forever.
        code, rows = self.stop_now()
        self.assertEqual((code, rows), (1, []))
        self.assertIn("'m'", self.err.getvalue())

    def test_keys_with_no_rows_are_refused(self):
        self.answer(hits=1, misses=0)
        with open(self.keys, "w", encoding="utf-8") as f:
            f.write(HEADER)
        code, rows = self.stop_now()
        self.assertEqual((code, rows), (1, []))
        self.assertIn("no rows", self.err.getvalue())

    def test_an_empty_confirmed_path_still_takes_stop_now(self):
        with self.assertRaises(SystemExit) as raised:
            slice_score.main([self.keys, self.runs, "m", "--confirmed", ""],
                             io.StringIO(), io.StringIO())
        self.assertEqual(raised.exception.code, 2)

    def test_confirmed_takes_stop_now(self):
        with self.assertRaises(SystemExit) as raised:
            slice_score.main([self.keys, self.runs, "m", "--confirmed",
                              self.confirmed], io.StringIO(), io.StringIO())
        self.assertEqual(raised.exception.code, 2)

    def test_stop_now_takes_no_table_flags(self):
        with self.assertRaises(SystemExit) as raised:
            self.stop_now("--entry", "nvidia/m")
        self.assertEqual(raised.exception.code, 2)

    def test_stop_now_takes_no_write(self):
        with self.assertRaises(SystemExit) as raised:
            self.stop_now("--write", os.path.join(self.runs, "t.tsv"))
        self.assertEqual(raised.exception.code, 2)


class ModelNameTest(unittest.TestCase):

    def test_the_chain_entry_keeps_its_effort(self):
        self.assertEqual(slice_score.model_name("yubaba/qwen3.8-27b#medium"),
                         "yubaba-qwen3.8-27b-medium")

    def test_runs_of_other_characters_collapse(self):
        self.assertEqual(
            slice_score.model_name(
                "cloudflare-workers-ai/@cf/nvidia/nemotron-3-120b-a12b"),
            "cloudflare-workers-ai-cf-nvidia-nemotron-3-120b-a12b")


class WriteTest(unittest.TestCase):

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.runs = self.dir.name
        self.keys = os.path.join(self.runs, "keys.tsv")
        with open(self.keys, "w", encoding="utf-8") as f:
            f.write(HEADER + "\t".join(pos("c10", "tests", "a", "t")) + "\n"
                    + "\t".join(pos("c13", "errors", "b", "e")) + "\n")
        os.makedirs(os.path.join(self.runs, "m", "c10"))
        with open(os.path.join(self.runs, "m", "c10", "worker.out"), "w",
                  encoding="utf-8") as f:
            f.write(FIX + "should | a.py:1 | t\n")
        self.table = os.path.join(self.runs, "slice-screen.tsv")

    def write(self, *tags):
        return slice_score.main(
            [self.keys, self.runs, *tags, "--write", self.table,
             "--entry", "agy/gemini-4-argon-high", "--corpus", "C2n",
             "--measured", "2026-11-06", "--evidence", "note.md"],
            io.StringIO(), io.StringIO())

    def rows(self):
        with open(self.table, encoding="utf-8") as f:
            return [line.split("\t") for line in f.read().splitlines()]

    def test_a_new_table_has_the_header_and_one_row_per_slice(self):
        self.assertEqual(self.write("m"), 0)
        rows = self.rows()
        self.assertEqual(rows[0], list(slice_score.TABLE_COLUMNS))
        self.assertEqual([r[:2] for r in rows[1:]],
                         [["agy-gemini-4-argon-high", "tests"],
                          ["agy-gemini-4-argon-high", "errors"]])
        tests = dict(zip(rows[0], rows[1]))
        self.assertEqual((tests["hits"], tests["positives"], tests["status"],
                          tests["recall_lo"], tests["alarm_bar"],
                          tests["evidence"]),
                         ("1", "1", "advisory", "0.0500", "0", "note.md"))

    def test_a_row_names_the_scorer_that_wrote_it(self):
        # F872: review_verdict refuses a row whose scorer is not main's, so
        # the table cannot outlive a rule. The scorer covers the grammar too.
        here = os.path.dirname(os.path.abspath(slice_score.__file__))

        def read(path):
            with open(os.path.join(here, os.path.basename(path)), "rb") as f:
                return f.read()
        digest = slice_score.scorer_digest(read)
        self.write("m")
        rows = self.rows()
        self.assertEqual(dict(zip(rows[0], rows[1]))["scorer"], digest)

    def test_a_row_of_the_model_and_slice_is_replaced_in_place(self):
        width = len(slice_score.TABLE_COLUMNS) - 2
        other = ["max-claude-sonnet-5-5-high", "tests"] + ["x"] * width
        old = ["agy-gemini-4-argon-high", "tests"] + ["old"] * width
        with open(self.table, "w", encoding="utf-8") as f:
            for row in (slice_score.TABLE_COLUMNS, other, old):
                f.write("\t".join(row) + "\n")
        self.write("m")
        rows = self.rows()
        self.assertEqual(rows[1], other)
        self.assertEqual(rows[2][:4],
                         ["agy-gemini-4-argon-high", "tests", "C2n", "1"])
        self.assertEqual(rows[3][:2], ["agy-gemini-4-argon-high", "errors"])
        self.assertEqual(len(rows), 4)

    def test_every_duplicate_row_of_the_model_and_slice_is_replaced(self):
        width = len(slice_score.TABLE_COLUMNS) - 2
        old = ["agy-gemini-4-argon-high", "tests"] + ["old"] * width
        with open(self.table, "w", encoding="utf-8") as f:
            for row in (slice_score.TABLE_COLUMNS, old, old):
                f.write("\t".join(row) + "\n")
        self.write("m")
        self.assertEqual([r[:3] for r in self.rows()[1:]],
                         [["agy-gemini-4-argon-high", "tests", "C2n"],
                          ["agy-gemini-4-argon-high", "errors", "C2n"]])

    def test_a_table_of_other_columns_is_refused_and_left_alone(self):
        with open(self.table, "w", encoding="utf-8") as f:
            f.write("model\tslice\tscore\nx\ttests\t1\n")
        err = io.StringIO()
        code = slice_score.main(
            [self.keys, self.runs, "m", "--write", self.table, "--entry", "a/b",
             "--corpus", "C", "--measured", "D", "--evidence", "E"],
            io.StringIO(), err)
        self.assertEqual(code, 1)
        self.assertIn("columns", err.getvalue())
        with open(self.table, encoding="utf-8") as f:
            self.assertEqual(f.read(), "model\tslice\tscore\nx\ttests\t1\n")

    def test_an_empty_table_is_refused_and_left_alone(self):
        open(self.table, "w", encoding="utf-8").close()
        err = io.StringIO()
        code = slice_score.main(
            [self.keys, self.runs, "m", "--write", self.table, "--entry", "a/b",
             "--corpus", "C", "--measured", "D", "--evidence", "E"],
            io.StringIO(), err)
        self.assertEqual(code, 1)
        self.assertIn("columns", err.getvalue())
        self.assertEqual(os.path.getsize(self.table), 0)

    def test_a_failed_write_leaves_no_temporary_file(self):
        with mock.patch.object(slice_score.os, "replace",
                               side_effect=OSError("disk full")):
            with self.assertRaises(OSError):
                self.write("m")
        self.assertEqual(os.listdir(self.runs).count("slice-screen.tsv.tmp"),
                         0)
        self.assertFalse(os.path.exists(self.table))

    def test_writing_takes_exactly_one_tag(self):
        with self.assertRaises(SystemExit) as raised:
            self.write("m", "n")
        self.assertEqual(raised.exception.code, 2)

    def test_writing_needs_the_row_facts(self):
        with self.assertRaises(SystemExit) as raised:
            slice_score.main([self.keys, self.runs, "m", "--write", self.table,
                              "--entry", "agy/x"], io.StringIO(), io.StringIO())
        self.assertEqual(raised.exception.code, 2)
        self.assertFalse(os.path.exists(self.table))


if __name__ == "__main__":
    unittest.main()
