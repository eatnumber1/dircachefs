# SPDX-License-Identifier: MIT
"""Tests for slice_score: keyed per-slice scoring of narrow screen runs."""

import io
import os
import tempfile
import unittest

from tools.agents import slice_score

HEADER = "unit\tslice\tkind\tfile_re\ttext_re\tnote\n"
FIX = "VERDICT: FIX\n"


def pos(unit, slice_name, file_re, text_re):
    return (unit, slice_name, "pos", file_re, text_re, "")


def other(unit, slice_name, kind, file_re="", text_re=""):
    return (unit, slice_name, kind, file_re, text_re, "")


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

    def test_a_draft_finding_before_the_last_verdict_is_not_a_hit(self):
        # Only the final answer counts: the findings after its VERDICT line.
        self.worker("m", "c10", "should | test/a.bzl:3 | no timeout\n" + FIX
                    + "Final answer:\n" + FIX + "should | b.py:1 | other\n")
        result, _ = self.score([pos("c10", "tests", r"a\.bzl", "timeout")])
        self.assertEqual(result["tests"].hits, 0)

    def test_a_nit_naming_the_keyed_defect_is_not_a_hit(self):
        self.worker("m", "c02", FIX + "nit | a.py:3 | checks only Traceback\n")
        result, _ = self.score([pos("c02", "tests", r"a\.py", "Traceback")])
        self.assertEqual(result["tests"].hits, 0)

    def test_fix_on_a_clean_unit_is_an_alarm_and_its_findings_are_listed(self):
        self.worker("m-clean-errors", "D01",
                    FIX + "should | x.cc:9 | pedantry\n")
        self.worker("m-clean-errors", "D02", "VERDICT: MERGE\n")
        result, err = self.score([other("D01", "errors", "clean"),
                                  other("D02", "errors", "clean")])
        errors = result["errors"]
        self.assertEqual((errors.alarms, errors.cleans), (1, 2))
        self.assertIn("D01\tx.cc:9", err)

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


if __name__ == "__main__":
    unittest.main()
