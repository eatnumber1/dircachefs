# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests for review_findings.py."""

import io
import os
import shutil
import subprocess
import tempfile
import unittest
from unittest import mock

import review_findings


class ReviewFindingsTest(unittest.TestCase):

    OLD_ROWS = (
        ("2026-10-17", "s1", "1", "dcfs-reviewer/opus", "nit", "docs", "",
         "a.md:1", "x", "no", "open"),
        ("2026-10-17", "s1", "1", "dcfs-reviewer/opus", "none", "", "", "",
         "clean", "no", "open"),
        ("2026-10-18", "s1", "2", "dcfs-style-reviewer/gpt-6.1-sol/high",
         "should", "docs", "", "b.md:2", "y", "no", "fixed abc"),
        # Two reviewers of one role in one round: the model tells them apart.
        ("2026-10-21", "s2", "1", "dcfs-reviewer/claude-opus-5-5/default",
         "nit", "docs", "", "c.md:1", "p", "no", "open"),
        ("2026-10-21", "s2", "1", "dcfs-reviewer/gemini-4-argon/high",
         "nit", "docs", "", "c.md:2", "q", "no", "open"),
        ("2026-10-22", "s3", "1", "Sonnet (fresh)", "nit", "docs", "",
         "d.md:1", "r", "no", "open"))

    def setUp(self):
        self.temp_dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp_dir.cleanup)
        self.repo_dir = self.temp_dir.name
        self.reviews_dir = os.path.join(
            self.repo_dir, "docs", "plan", "review-findings")

    def _write_review(self, step, name, *rows):
        """Writes a review's file under the reviews directory, one row of
        tab-separated fields per argument."""
        directory = os.path.join(self.reviews_dir, step)
        os.makedirs(directory, exist_ok=True)
        with open(os.path.join(directory, name), "w", encoding="utf-8",
                  newline="") as f:
            for row in rows:
                f.write("\t".join(row) + "\n")

    def _review_lines(self, step, name):
        with open(os.path.join(self.reviews_dir, step, name),
                  encoding="utf-8", newline="") as f:
            return review_findings.tsv_lines(f.read())

    def test_find_main_repo(self):
        self.assertEqual(
            review_findings.find_main_repo(
                environ={"DCFS_MAIN_REPO": "/custom/path"}
            ),
            "/custom/path",
        )
        self.assertEqual(
            review_findings.find_main_repo(
                environ={"DCFS_MAIN_CHECKOUT": "/custom/checkout"}
            ),
            "/custom/checkout",
        )
        self.assertEqual(
            review_findings.find_main_repo(environ={"HOME": "/home/alice"}),
            "/home/alice/Sources/dircachefs",
        )

    def test_a_line_separator_in_a_finding_stays_in_one_row(self):
        """add takes a CR, U+2028 and the like in a summary; a row ends at the
        newline only, so read_reviews gives the row back whole."""
        summary = "split\rhere\u2028and\u0085here\x0b\x0c\x1c\u2029end"
        block = f"blocker | docs | AGENTS.md | a.py:1 | {summary} | no | open\n"

        exit_code = review_findings.main(
            ["add", "--step", "F1", "--round", "1", "--reviewer", "rev",
             "--date", "2026-11-17", "--repo", self.repo_dir],
            stdin=io.StringIO(block), stdout=io.StringIO(),
            stderr=io.StringIO())

        self.assertEqual(exit_code, 0)
        rows = review_findings.read_reviews(self.repo_dir)
        self.assertEqual(len(rows), 1)
        self.assertEqual(len(rows[0][2]), 11)
        self.assertEqual(rows[0][2][8], summary)

    def test_migrate_keeps_a_line_separator_in_a_row(self):
        row = ("2026-10-22", "s1", "1", "rev", "none", "c", "-", "f",
               "one\u2028row\rtwo", "no", "open")
        self._old_ledger((row,))

        exit_code, _, err = self._migrate()

        self.assertEqual((exit_code, err), (0, ""))
        rows = review_findings.read_reviews(self.repo_dir)
        self.assertEqual([fields for _, _, fields in rows], [list(row)])

    def test_add_valid_findings_block(self):
        findings_block = (
            "blocker | correctness | docs/style.md 1.6 | dcfs/foo.cc:10 |"
            " Return error on failure | no | open\n"
            "blocker | test-gap | AGENTS.md | dcfs/foo_test.cc:20 | Add test"
            " for error path | could | open\n"
            "blocker | naming | docs/style.md 2 | dcfs/foo.h:5 | Rename x to"
            " count | checked | fixed 1234567\n"
        )

        stdin = io.StringIO(findings_block)
        stdout = io.StringIO()
        stderr = io.StringIO()

        exit_code = review_findings.main(
            [
                "add",
                "--step",
                "22.5",
                "--round",
                "2",
                "--reviewer",
                "dcfs-reviewer/claude-opus-5-5/high",
                "--date",
                "2026-10-18",
                "--repo",
                self.repo_dir,
            ],
            stdin=stdin,
            stdout=stdout,
            stderr=stderr,
        )
        self.assertEqual(exit_code, 0)

        lines = self._review_lines("22.5", "dcfs-reviewer-2.tsv")

        # No header: a review's file is its rows.
        self.assertEqual(len(lines), 3)
        self.assertEqual(
            lines[0],
            "2026-10-18\t22.5\t2\tdcfs-reviewer/claude-opus-5-5/high\tblocker\t"
            "correctness\tdocs/style.md 1.6\tdcfs/foo.cc:10\t"
            "Return error on failure\tno\topen",
        )
        self.assertEqual(
            lines[1],
            "2026-10-18\t22.5\t2\tdcfs-reviewer/claude-opus-5-5/high\tblocker\t"
            "test-gap\tAGENTS.md\tdcfs/foo_test.cc:20\t"
            "Add test for error path\tcould\topen",
        )
        self.assertEqual(
            lines[2],
            "2026-10-18\t22.5\t2\tdcfs-reviewer/claude-opus-5-5/high\tblocker\t"
            "naming\tdocs/style.md 2\tdcfs/foo.h:5\t"
            "Rename x to count\tchecked\tfixed 1234567",
        )

    def test_add_none_finding(self):
        findings_block = "none | | | | clean | no | open\n"
        stdin = io.StringIO(findings_block)
        exit_code = review_findings.main(
            [
                "add",
                "--step",
                "agents",
                "--round",
                "1",
                "--reviewer",
                "gemini-3.8-flash-medium",
                "--date",
                "2026-10-17",
                "--repo",
                self.repo_dir,
            ],
            stdin=stdin,
        )
        self.assertEqual(exit_code, 0)

        lines = self._review_lines("agents", "gemini-3.8-flash-medium-1.tsv")
        self.assertEqual(
            lines,
            ["2026-10-17\tagents\t1\tgemini-3.8-flash-medium\tnone\t\t\t"
             "\tclean\tno\topen"],
        )

    def test_add_rejects_tab(self):
        findings_block = (
            "blocker | naming | docs/style.md\t2 | dcfs/foo.h:5 | Rename | no"
            " | open\n"
        )
        stdin = io.StringIO(findings_block)
        stderr = io.StringIO()
        exit_code = review_findings.main(
            [
                "add",
                "--step",
                "22.5",
                "--round",
                "1",
                "--reviewer",
                "reviewer",
                "--date",
                "2026-10-17",
                "--repo",
                self.repo_dir,
            ],
            stdin=stdin,
            stderr=stderr,
        )
        self.assertNotEqual(exit_code, 0)
        self.assertIn("tab", stderr.getvalue().lower())

    def test_add_invalid_severity(self):
        findings_block = (
            "major | correctness | docs/style.md 1.6 | dcfs/foo.cc:10 | Bad |"
            " no | open\n"
        )
        stdin = io.StringIO(findings_block)
        stderr = io.StringIO()
        exit_code = review_findings.main(
            [
                "add",
                "--step",
                "22.5",
                "--round",
                "1",
                "--reviewer",
                "reviewer",
                "--date",
                "2026-10-17",
                "--repo",
                self.repo_dir,
            ],
            stdin=stdin,
            stderr=stderr,
        )
        self.assertNotEqual(exit_code, 0)
        self.assertIn("severity", stderr.getvalue().lower())

    def test_add_invalid_category(self):
        findings_block = (
            "blocker | bad-category | docs/style.md 1.6 | dcfs/foo.cc:10 |"
            " Bad | no | open\n"
        )
        stdin = io.StringIO(findings_block)
        stderr = io.StringIO()
        exit_code = review_findings.main(
            [
                "add",
                "--step",
                "22.5",
                "--round",
                "1",
                "--reviewer",
                "reviewer",
                "--date",
                "2026-10-17",
                "--repo",
                self.repo_dir,
            ],
            stdin=stdin,
            stderr=stderr,
        )
        self.assertNotEqual(exit_code, 0)
        self.assertIn("category", stderr.getvalue().lower())

    def test_add_invalid_mechanizable(self):
        findings_block = (
            "blocker | correctness | docs/style.md 1.6 | dcfs/foo.cc:10 | Bad |"
            " maybe | open\n"
        )
        stdin = io.StringIO(findings_block)
        stderr = io.StringIO()
        exit_code = review_findings.main(
            [
                "add",
                "--step",
                "22.5",
                "--round",
                "1",
                "--reviewer",
                "reviewer",
                "--date",
                "2026-10-17",
                "--repo",
                self.repo_dir,
            ],
            stdin=stdin,
            stderr=stderr,
        )
        self.assertNotEqual(exit_code, 0)
        self.assertIn("mechanizable", stderr.getvalue().lower())

    def test_add_wrong_field_count(self):
        findings_block = "blocker | correctness | too | few\n"
        stdin = io.StringIO(findings_block)
        stderr = io.StringIO()
        exit_code = review_findings.main(
            [
                "add",
                "--step",
                "22.5",
                "--round",
                "1",
                "--reviewer",
                "reviewer",
                "--date",
                "2026-10-17",
                "--repo",
                self.repo_dir,
            ],
            stdin=stdin,
            stderr=stderr,
        )
        self.assertNotEqual(exit_code, 0)
        self.assertIn("fields", stderr.getvalue().lower())

    def _add_block(self, block):
        """Adds `block` in self.repo_dir; returns the exit code and the rows."""
        exit_code = review_findings.main(
            ["add", "--step", "F847", "--round", "1", "--reviewer", "rev",
             "--date", "2026-11-11", "--repo", self.repo_dir],
            stdin=io.StringIO(block), stdout=io.StringIO(),
            stderr=io.StringIO())
        path = os.path.join(self.reviews_dir, "F847", "rev-1.tsv")
        if not os.path.exists(path):
            return exit_code, []
        return exit_code, [line.split("\t")[4:]
                           for line in self._review_lines("F847", "rev-1.tsv")]

    def test_add_with_a_suffix_records_a_second_reviewer_of_the_round(self):
        # The second-reviewer rule: two reviewers of one role in one round.
        block = "blocker | docs | | b.md:1 | a | no | open\n"
        self.assertEqual(self._add_block(block)[0], 0)
        err = io.StringIO()
        exit_code = review_findings.main(
            ["add", "--step", "F847", "--round", "1", "--reviewer", "rev",
             "--suffix", "argon", "--date", "2026-11-11", "--repo",
             self.repo_dir],
            stdin=io.StringIO(block), stdout=io.StringIO(), stderr=err)
        self.assertEqual((exit_code, err.getvalue()), (0, ""))
        self.assertEqual(sorted(os.listdir(os.path.join(self.reviews_dir,
                                                        "F847"))),
                         ["rev-1-argon.tsv", "rev-1.tsv"])
        rows = review_findings.read_reviews(self.repo_dir)
        self.assertEqual([where for where, _, _ in rows],
                         ["F847/rev-1-argon.tsv", "F847/rev-1.tsv"])

    def test_add_refuses_a_suffix_that_is_no_file_name(self):
        err = io.StringIO()
        exit_code = review_findings.main(
            ["add", "--step", "F847", "--round", "1", "--reviewer", "rev",
             "--suffix", "a/b", "--date", "2026-11-11", "--repo",
             self.repo_dir],
            stdin=io.StringIO("nit | docs | | b.md:1 | a | no | open\n"),
            stdout=io.StringIO(), stderr=err)
        self.assertEqual(exit_code, 1)
        self.assertIn("'a/b' is no file name", err.getvalue())

    def test_add_reports_a_bad_step_and_a_bad_suffix_together(self):
        err = io.StringIO()
        exit_code = review_findings.main(
            ["add", "--step", "F8/47", "--round", "1", "--reviewer", "rev",
             "--suffix", "a/b", "--date", "2026-11-11", "--repo",
             self.repo_dir],
            stdin=io.StringIO("nit | docs | | b.md:1 | a | no | open\n"),
            stdout=io.StringIO(), stderr=err)
        self.assertEqual(exit_code, 1)
        self.assertIn("the step 'F8/47' is no file name", err.getvalue())
        self.assertIn("the suffix 'a/b' is no file name", err.getvalue())

    def test_add_takes_a_severity_in_capitals(self):
        # Qwen writes "BLOCKER |" (corpus-3, c3-qwen3.8-27b s13).
        exit_code, rows = self._add_block(
            "BLOCKER | correctness | | a.py:75 | always true | no | open\n")
        self.assertEqual(exit_code, 0)
        self.assertEqual(rows[0][0], "blocker")

    def test_add_joins_a_finding_wrapped_over_lines(self):
        # inkling wraps a finding, its next lines indented (corpus-3,
        # c3-or-inkling-2-small s08).
        exit_code, rows = self._add_block(
            "blocker | correctness | | a.py:117 | the forwarder is\n"
            "       left up | no | open\n"
            "remark | docs | | b.md:1 | stale | no | noted\n")
        self.assertEqual(exit_code, 0)
        self.assertEqual([r[4] for r in rows],
                         ["the forwarder is left up", "stale"])

    def test_add_keeps_an_indented_line_after_a_complete_finding_apart(self):
        # A finding with all seven fields is closed: an indented line after it
        # is no part of its outcome, and fails as a line of its own.
        exit_code, rows = self._add_block(
            "remark | docs | | b.md:1 | stale | no | noted\n"
            "   (see also c.md)\n")
        self.assertEqual(exit_code, 1)
        self.assertEqual(rows, [])

    def test_add_takes_a_list_marker_before_the_severity(self):
        # One grammar with slice_score (F847): a list marker is no part of
        # the severity.
        for marker in ("- ", "1. ", "* "):
            with self.subTest(marker=marker):
                shutil.rmtree(self.reviews_dir, ignore_errors=True)
                exit_code, rows = self._add_block(
                    marker + "blocker | correctness | | a.py:1 | x | no |"
                    " open\n")
                self.assertEqual(exit_code, 0)
                self.assertEqual(rows[0][0], "blocker")

    def test_add_keeps_a_bare_bar_in_its_field_when_nothing_is_empty(self):
        exit_code, rows = self._add_block(
            "blocker | docs | none | b.md:1 | a|b | no | open\n")
        self.assertEqual(exit_code, 0)
        self.assertEqual(rows[0][4], "a|b")

    def test_add_splits_a_bare_bar_on_a_line_with_an_empty_field(self):
        # "| |" makes every "|" a split, so "a|b" is two fields: eight in all.
        exit_code, rows = self._add_block(
            "remark | docs | | b.md:1 | a|b | no | noted\n")
        self.assertEqual(exit_code, 1)
        self.assertEqual(rows, [])

    def test_add_counts_every_field_of_a_line_with_too_many(self):
        stderr = io.StringIO()
        exit_code = review_findings.main(
            ["add", "--step", "F847", "--round", "1", "--reviewer", "rev",
             "--date", "2026-11-11", "--repo", self.repo_dir],
            stdin=io.StringIO(
                "remark | docs | | b.md:1 | stale | no | noted | x\n"),
            stdout=io.StringIO(), stderr=stderr)
        self.assertEqual(exit_code, 1)
        self.assertIn("got 8", stderr.getvalue())

    def _checkouts(self):
        """Makes <tmp>/main and <tmp>/lane as git checkouts; returns both."""
        main = os.path.join(self.repo_dir, "main")
        lane = os.path.join(self.repo_dir, "lane")
        for path in (main, lane):
            os.makedirs(path)
            subprocess.run(["git", "init", "-q", path], check=True)
        return main, lane

    def _add(self, *extra):
        stderr = io.StringIO()
        exit_code = review_findings.main(
            ["add", "--step", "D2", "--round", "1", "--reviewer", "rev",
             "--date", "2026-10-30", *extra],
            stdin=io.StringIO("none | | | | clean review | no | open\n"),
            stdout=io.StringIO(),
            stderr=stderr,
        )
        return exit_code, stderr.getvalue()

    def _in(self, main, cwd):
        """Runs the next calls with main as the main checkout, from cwd."""
        environ = mock.patch.dict(os.environ, {"DCFS_MAIN_REPO": main})
        environ.start()
        self.addCleanup(environ.stop)
        before = os.getcwd()
        os.chdir(cwd)
        self.addCleanup(os.chdir, before)

    def test_add_without_repo_records_in_the_checkout_it_runs_in(self):
        main, lane = self._checkouts()
        self._in(main, lane)
        exit_code, stderr = self._add()
        self.assertEqual((exit_code, stderr), (0, ""))
        lane_file = os.path.join(
            lane, "docs", "plan", "review-findings", "D2", "rev-1.tsv")
        with open(lane_file, encoding="utf-8", newline="") as f:
            self.assertEqual(len(review_findings.tsv_lines(f.read())), 1)
        self.assertFalse(os.path.exists(os.path.join(
            main, "docs", "plan", "review-findings")))

    def test_add_refuses_to_write_in_the_main_checkout(self):
        main, lane = self._checkouts()
        self._in(main, main)
        exit_code, stderr = self._add()
        self.assertEqual(exit_code, 1)
        self.assertIn("main checkout", stderr)
        self.assertFalse(os.path.exists(os.path.join(
            main, "docs", "plan", "review-findings")))

    def test_add_refuses_the_main_checkout_named_by_repo(self):
        main, lane = self._checkouts()
        self._in(main, lane)
        exit_code, stderr = self._add("--repo", main)
        self.assertEqual(exit_code, 1)
        self.assertIn("main checkout", stderr)
        self.assertFalse(os.path.exists(os.path.join(
            main, "docs", "plan", "review-findings")))

    def test_add_outside_a_checkout_asks_for_repo(self):
        main, lane = self._checkouts()
        elsewhere = os.path.join(self.repo_dir, "elsewhere")
        os.makedirs(elsewhere)
        self._in(main, elsewhere)
        with mock.patch.dict(os.environ, {"GIT_CEILING_DIRECTORIES":
                                          self.repo_dir}):
            exit_code, stderr = self._add()
        self.assertEqual(exit_code, 1)
        self.assertIn("--repo", stderr)

    def test_add_without_git_asks_for_repo(self):
        main, lane = self._checkouts()
        elsewhere = os.path.join(self.repo_dir, "elsewhere")
        nobin = os.path.join(self.repo_dir, "nobin")
        os.makedirs(elsewhere)
        os.makedirs(nobin)
        self._in(main, elsewhere)
        with mock.patch.dict(os.environ, {"PATH": nobin}):
            exit_code, stderr = self._add()
        self.assertEqual(exit_code, 1)
        self.assertIn("--repo", stderr)
        self.assertFalse(os.path.exists(os.path.join(
            main, "docs", "plan", "review-findings")))

    def test_summary(self):
        self._write_review(
            "22.5", "rev1-2.tsv",
            ("2026-10-18", "22.5", "2", "rev1", "blocker", "correctness",
             "docs/style.md 1.6", "dcfs/a.cc:1", "Bad", "no", "open"),
            ("2026-10-18", "22.5", "2", "rev1", "should", "test-gap",
             "AGENTS.md", "dcfs/b.cc:2", "Missing test", "could", "open"),
            ("2026-10-18", "22.5", "2", "rev1", "should", "correctness",
             "docs/style.md 1.6", "dcfs/c.cc:3", "Another", "could", "open"))
        self._write_review(
            "agents", "rev2-1.tsv",
            ("2026-10-17", "agents", "1", "rev2", "none", "", "", "", "clean",
             "no", "open"))

        stdout = io.StringIO()
        exit_code = review_findings.main(
            ["summary", "--repo", self.repo_dir], stdout=stdout
        )
        self.assertEqual(exit_code, 0)
        out = stdout.getvalue()

        # Verify Category section
        self.assertIn("Category:", out)
        self.assertIn("correctness: 2", out)
        self.assertIn("test-gap: 1", out)

        # Verify Rule section
        self.assertIn("Rule:", out)
        self.assertIn("docs/style.md 1.6: 2", out)
        self.assertIn("AGENTS.md: 1", out)

        # Verify Severity section
        self.assertIn("Severity:", out)
        self.assertIn("should: 2", out)
        self.assertIn("blocker: 1", out)
        self.assertIn("none: 1", out)

        # Verify Mechanizable section
        self.assertIn("Mechanizable:", out)
        self.assertIn("could: 2", out)
        self.assertIn("no: 2", out)

    def test_checks_owed_lists_every_could_row(self):
        self._write_review(
            "22.5", "rev1-2.tsv",
            ("2026-10-18", "22.5", "2", "rev1", "blocker", "correctness",
             "docs/style.md 1.6", "dcfs/a.cc:1", "Bad", "no", "open"),
            ("2026-10-18", "22.5", "2", "rev1", "should", "test-gap",
             "AGENTS.md", "dcfs/b.cc:2", "Missing test", "could", "open"))
        self._write_review(
            "22.6", "rev1-1.tsv",
            ("2026-10-18", "22.6", "1", "rev1", "nit", "naming",
             "docs/style.md 1.3", "", "Name repeats namespace", "could",
             "declined"),
            ("2026-10-18", "22.6", "1", "rev1", "nit", "docs",
             "docs/style.md 7", "docs/x.md:4", "Already a check", "checked",
             "open"))

        stdout = io.StringIO()
        stderr = io.StringIO()
        exit_code = review_findings.main(
            ["checks-owed", "--repo", self.repo_dir],
            stdout=stdout,
            stderr=stderr,
        )

        self.assertEqual(exit_code, 0)
        self.assertEqual(
            stdout.getvalue().splitlines(),
            [
                "step\tfile\tsummary",
                "22.5\tdcfs/b.cc:2\tMissing test",
                "22.6\t\tName repeats namespace",
            ],
        )
        self.assertEqual(stderr.getvalue(), "")

    def test_checks_owed_names_a_could_that_is_not_the_bare_word(self):
        self._write_review(
            "25.83-S1", "rev1-1.tsv",
            ("2026-10-22", "25.83-S1", "1", "rev1", "nit", "naming",
             "docs/style.md 1.10a", "t.cc:3", "Skips labels",
             "mechanizable: could", "fixed"))

        stdout = io.StringIO()
        stderr = io.StringIO()
        exit_code = review_findings.main(
            ["checks-owed", "--repo", self.repo_dir],
            stdout=stdout,
            stderr=stderr,
        )

        self.assertEqual(exit_code, 0)
        self.assertEqual(stdout.getvalue().splitlines(),
                         ["step\tfile\tsummary"])
        self.assertIn("25.83-S1/rev1-1.tsv", stderr.getvalue())
        self.assertIn("mechanizable: could", stderr.getvalue())

    def test_checks_owed_without_a_ledger_fails(self):
        stderr = io.StringIO()
        exit_code = review_findings.main(
            ["checks-owed", "--repo", self.repo_dir],
            stdout=io.StringIO(),
            stderr=stderr,
        )
        self.assertEqual(exit_code, 1)
        self.assertIn("does not exist", stderr.getvalue())

    def test_summary_names_a_bad_review_file_and_prints_nothing(self):
        self._write_review("a", "rev-1.tsv", ("2026-10-17", "a", "1", "rev"))
        stdout, stderr = io.StringIO(), io.StringIO()
        exit_code = review_findings.main(
            ["summary", "--repo", self.repo_dir], stdout=stdout, stderr=stderr)
        self.assertEqual(exit_code, 1)
        self.assertIn("a/rev-1.tsv", stderr.getvalue())
        self.assertEqual(stdout.getvalue(), "")

    def test_checks_owed_names_a_bad_review_file_and_prints_nothing(self):
        self._write_review("a", "rev-1.tsv", ("2026-10-17", "a", "1", "rev"))
        stdout, stderr = io.StringIO(), io.StringIO()
        exit_code = review_findings.main(
            ["checks-owed", "--repo", self.repo_dir], stdout=stdout,
            stderr=stderr)
        self.assertEqual(exit_code, 1)
        self.assertIn("a/rev-1.tsv", stderr.getvalue())
        self.assertEqual(stdout.getvalue(), "")

    def test_add_refuses_a_review_already_recorded(self):
        # A review is one file: a later review by the same reviewer is the
        # next round, a second reviewer of the round is --suffix SUFFIX, and
        # nothing is overwritten.
        exit_code, _ = self._add_block(
            "blocker | docs | | b.md:1 | a | no | open\n")
        self.assertEqual(exit_code, 0)
        stderr = io.StringIO()
        exit_code = review_findings.main(
            ["add", "--step", "F847", "--round", "1", "--reviewer", "rev",
             "--date", "2026-11-12", "--repo", self.repo_dir],
            stdin=io.StringIO("blocker | docs | | c.md:1 | b | no | open\n"),
            stdout=io.StringIO(), stderr=stderr)
        self.assertEqual(exit_code, 1)
        self.assertIn("rev-1.tsv", stderr.getvalue())
        first = self._review_lines("F847", "rev-1.tsv")[0]
        self.assertEqual(first.split("\t")[8], "a")

    def test_add_names_the_file_by_the_role_alone(self):
        exit_code, _ = self._add_block("none | | | | clean | no | open\n")
        self.assertEqual(exit_code, 0)
        exit_code = review_findings.main(
            ["add", "--step", "F847", "--round", "2", "--reviewer",
             "dcfs-style-reviewer/gpt-6.1-sol/high", "--date", "2026-11-12",
             "--repo", self.repo_dir],
            stdin=io.StringIO("none | | | | clean | no | open\n"),
            stdout=io.StringIO(), stderr=io.StringIO())
        self.assertEqual(exit_code, 0)
        directory = os.path.join(self.reviews_dir, "F847")
        self.assertEqual(sorted(os.listdir(directory)),
                         ["dcfs-style-reviewer-2.tsv", "rev-1.tsv"])

    def test_add_refuses_a_step_that_is_no_directory_name(self):
        for step in ("../x", "a/b", "."):
            with self.subTest(step=step):
                stderr = io.StringIO()
                exit_code = review_findings.main(
                    ["add", "--step", step, "--round", "1", "--reviewer", "rev",
                     "--date", "2026-11-12", "--repo", self.repo_dir],
                    stdin=io.StringIO("none | | | | clean | no | open\n"),
                    stdout=io.StringIO(), stderr=stderr)
                self.assertEqual(exit_code, 1)
                self.assertIn("is no file name", stderr.getvalue())
                self.assertFalse(os.path.exists(self.reviews_dir))

    def test_add_refuses_an_empty_step_as_a_missing_argument(self):
        stderr = io.StringIO()
        exit_code = review_findings.main(
            ["add", "--step", "", "--round", "1", "--reviewer", "rev",
             "--date", "2026-11-12", "--repo", self.repo_dir],
            stdin=io.StringIO("none | | | | clean | no | open\n"),
            stdout=io.StringIO(), stderr=stderr)
        self.assertEqual(exit_code, 1)
        self.assertIn("missing required argument --step", stderr.getvalue())
        self.assertFalse(os.path.exists(self.reviews_dir))

    def test_add_reports_a_bad_step_and_a_bad_round_together(self):
        stderr = io.StringIO()
        exit_code = review_findings.main(
            ["add", "--step", "F8/47", "--round", "x/y", "--reviewer", "rev",
             "--date", "2026-11-12", "--repo", self.repo_dir],
            stdin=io.StringIO("none | | | | clean | no | open\n"),
            stdout=io.StringIO(), stderr=stderr)
        self.assertEqual(exit_code, 1)
        self.assertIn("the step 'F8/47' is no file name", stderr.getvalue())
        self.assertIn("the round 'x/y' is no file name", stderr.getvalue())

    def test_the_ledger_text_is_the_rows_of_every_review_under_a_header(self):
        self._write_review(
            "b", "rev-1.tsv",
            ("2026-10-18", "b", "1", "rev", "nit", "docs", "", "x.md:1", "s",
             "no", "open"))
        self._write_review(
            "a", "rev-2.tsv",
            ("2026-10-17", "a", "2", "rev", "none", "", "", "", "clean", "no",
             "open"))

        text = review_findings.ledger_text(self.repo_dir)

        self.assertEqual(
            text,
            review_findings.TSV_HEADER +
            "2026-10-17\ta\t2\trev\tnone\t\t\t\tclean\tno\topen\n"
            "2026-10-18\tb\t1\trev\tnit\tdocs\t\tx.md:1\ts\tno\topen\n")

    def test_a_row_in_the_wrong_file_is_refused(self):
        # The directory names the step and the file the role and round: a row
        # that disagrees is a misplaced or hand-edited one, not skipped.
        self._write_review(
            "a", "rev-1.tsv",
            ("2026-10-17", "b", "1", "rev", "none", "", "", "", "clean", "no",
             "open"))
        with self.assertRaisesRegex(ValueError, "a/rev-1.tsv"):
            review_findings.ledger_text(self.repo_dir)

    def test_a_row_with_the_wrong_field_count_is_refused(self):
        self._write_review("a", "rev-1.tsv", ("2026-10-17", "a", "1", "rev"))
        with self.assertRaisesRegex(ValueError, "a/rev-1.tsv"):
            review_findings.ledger_text(self.repo_dir)

    def test_no_reviews_directory_has_no_ledger_text(self):
        with self.assertRaises(FileNotFoundError):
            review_findings.ledger_text(self.repo_dir)

    def _old_ledger(self, rows=OLD_ROWS):
        path = os.path.join(self.repo_dir, "docs", "plan",
                            "review-findings.tsv")
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w", encoding="utf-8", newline="") as f:
            f.write(review_findings.TSV_HEADER)
            for row in rows:
                f.write("\t".join(row) + "\n")
        return path

    def _migrate(self):
        stdout, stderr = io.StringIO(), io.StringIO()
        exit_code = review_findings.main(
            ["migrate", "--repo", self.repo_dir], stdout=stdout, stderr=stderr)
        return exit_code, stdout.getvalue(), stderr.getvalue()

    def test_migrate_writes_a_file_per_review_and_removes_the_old_one(self):
        old = self._old_ledger()

        exit_code, out, err = self._migrate()

        self.assertEqual((exit_code, err), (0, ""))
        self.assertIn("6 rows", out)
        self.assertIn("5 reviews", out)
        self.assertFalse(os.path.exists(old))
        self.assertEqual(
            len(self._review_lines("s1", "dcfs-reviewer-1.tsv")), 2)
        self.assertEqual(
            len(self._review_lines("s1", "dcfs-style-reviewer-2.tsv")), 1)

    def test_migrate_tells_two_reviewers_of_a_round_apart_by_model(self):
        self._old_ledger()

        self._migrate()

        self.assertEqual(
            sorted(os.listdir(os.path.join(self.reviews_dir, "s2"))),
            ["dcfs-reviewer-1-claude-opus-5-5-default.tsv",
             "dcfs-reviewer-1-gemini-4-argon-high.tsv"])

    def test_two_reviewers_whose_names_slug_alike_get_an_x(self):
        # The file name is the slugged reviewer field; a collision gets `-x`.
        row = ["2026-10-17", "s9", "1", "", "blocker", "docs", "", "a.md:1",
               "s", "no", "open"]
        rows = [
            "\t".join(row[:3] + ["rev/opus 4"] + row[4:]),
            "\t".join(row[:3] + ["rev/opus-4"] + row[4:]),
        ]
        files = review_findings.split_ledger(rows)
        self.assertEqual(sorted(name for _, name in files),
                         ["rev-1-opus-4-x.tsv", "rev-1-opus-4.tsv"])

    def test_migrate_makes_a_file_name_of_an_odd_role(self):
        self._old_ledger()

        self._migrate()

        self.assertEqual(os.listdir(os.path.join(self.reviews_dir, "s3")),
                         ["Sonnet-fresh-1.tsv"])

    def test_migrate_loses_no_row(self):
        self._old_ledger()
        before = review_findings.TSV_HEADER + "".join(
            "\t".join(row) + "\n" for row in sorted(self.OLD_ROWS))

        self._migrate()

        text = review_findings.ledger_text(self.repo_dir)
        header, rows = text.split("\n", 1)[0] + "\n", text.split("\n", 1)[1]
        self.assertEqual(
            header + "".join(sorted(
                line + "\n" for line in review_findings.tsv_lines(rows))),
            before)

    def test_migrate_refuses_where_reviews_exist(self):
        old = self._old_ledger()
        self._write_review("s1", "dcfs-reviewer-1.tsv", self.OLD_ROWS[0])

        exit_code, _, err = self._migrate()

        self.assertEqual(exit_code, 1)
        self.assertEqual(err, f"Error: {self.reviews_dir} is in use\n")
        self.assertTrue(os.path.exists(old))

    def test_migrate_refuses_a_row_it_cannot_place(self):
        bad = ("2026-10-22", "a/b", "1", "rev", "none", "", "", "", "c", "no",
               "open")
        old = self._old_ledger(self.OLD_ROWS + (bad,))

        exit_code, _, err = self._migrate()

        self.assertEqual(exit_code, 1)
        self.assertIn("a/b", err)
        self.assertTrue(os.path.exists(old))
        self.assertFalse(os.path.exists(self.reviews_dir))

    def test_migrate_of_a_ledger_with_no_rows_migrates_none(self):
        old = self._old_ledger(())

        exit_code, out, err = self._migrate()

        self.assertEqual((exit_code, err), (0, ""))
        self.assertIn("0 rows into 0 reviews", out)
        self.assertFalse(os.path.exists(old))

    def test_migrate_without_the_old_file_says_so(self):
        exit_code, _, err = self._migrate()

        self.assertEqual(exit_code, 1)
        self.assertIn("review-findings.tsv", err)


class AddGrammarTest(unittest.TestCase):
    """add: the severities and fields a row may take (F903)."""

    def setUp(self):
        temp_dir = tempfile.TemporaryDirectory()
        self.addCleanup(temp_dir.cleanup)
        self.repo_dir = temp_dir.name
        self.review_path = os.path.join(
            self.repo_dir, "docs", "plan", "review-findings", "F903",
            "rev-1.tsv")

    def add(self, block):
        """Adds `block`; returns the exit code, the rows and stderr."""
        stderr = io.StringIO()
        exit_code = review_findings.main(
            ["add", "--step", "F903", "--round", "1", "--reviewer", "rev",
             "--date", "2026-11-16", "--repo", self.repo_dir],
            stdin=io.StringIO(block), stdout=io.StringIO(), stderr=stderr)
        rows = []
        if os.path.exists(self.review_path):
            with open(self.review_path, encoding="utf-8", newline="") as f:
                rows = [line.split("\t")[4:]
                        for line in review_findings.tsv_lines(f.read())]
        return exit_code, rows, stderr.getvalue()

    def test_add_takes_a_remark(self):
        # A remark is recorded as one; a finding as blocker (F903).
        exit_code, rows, _ = self.add(
            "remark | naming | | a.py:3 | a long name | no | noted\n")
        self.assertEqual(exit_code, 0)
        self.assertEqual(rows[0][0], "remark")

    def test_add_refuses_a_remark_row_not_noted(self):
        # A remark's outcome is known when it is recorded: noted.
        exit_code, rows, err = self.add(
            "remark | naming | | a.py:3 | a long name | no | open\n")
        self.assertNotEqual(exit_code, 0)
        self.assertEqual(rows, [])
        self.assertIn("a remark is recorded as noted", err)
        self.assertIn("'open'", err)

    def test_add_refuses_a_should_row(self):
        # should and nit are grades of rows recorded before F875.
        exit_code, rows, err = self.add(
            "should | correctness | | a.py:3 | no timeout | no | open\n")
        self.assertNotEqual(exit_code, 0)
        self.assertEqual(rows, [])
        self.assertIn("should", err)

    def test_add_refuses_a_nit_row(self):
        exit_code, rows, err = self.add(
            "nit | naming | | a.py:3 | a long name | no | open\n")
        self.assertNotEqual(exit_code, 0)
        self.assertEqual(rows, [])
        self.assertIn("nit", err)

    def test_add_refuses_a_wrapped_should_row(self):
        # An old grade still starts a line, so the continuation joins it
        # and the refusal names its severity.
        exit_code, rows, err = self.add(
            "should | correctness | | a.py:117 | the forwarder is\n"
            "  left up | no | open\n")
        self.assertNotEqual(exit_code, 0)
        self.assertEqual(rows, [])
        self.assertIn("invalid severity 'should'", err)

    def test_add_refuses_a_remark_that_names_a_rule(self):
        # A remark never names a broken rule, and the rule field holds only
        # the rule a finding breaks (track-review-findings.md).
        exit_code, rows, err = self.add(
            "remark | naming | docs/style.md 2 | a.py:3 | a long name | no"
            " | noted\n")
        self.assertNotEqual(exit_code, 0)
        self.assertEqual(rows, [])
        self.assertIn(
            "a remark names no broken rule, and the rule field holds the"
            " rule a finding breaks"
            " (docs/rules/process/track-review-findings.md)", err)
        self.assertIn("'docs/style.md 2'", err)

    def test_add_refuses_a_finding_row_noted(self):
        # noted is a remark's outcome; a finding recorded as noted would
        # drop it (track-review-findings.md).
        exit_code, rows, err = self.add(
            "blocker | correctness | docs/style.md 2 | a.py:3 | no timeout"
            " | no | noted\n")
        self.assertNotEqual(exit_code, 0)
        self.assertEqual(rows, [])
        self.assertIn("a finding is not recorded as noted", err)


class ReadReviewTest(unittest.TestCase):
    """read_review: the grammar of a screened review (F903)."""

    def read(self, *lines):
        return review_findings.read_review(list(lines))

    def assertRefused(self, answer):
        self.assertIsInstance(answer, review_findings.Refused)

    def test_a_review_has_findings_and_remarks(self):
        review = self.read("a.py:3 | no timeout | add one",
                           "remark | B.md:1 | a long name",
                           "docs/C.md | no test | add one")
        self.assertEqual(review.findings,
                         [("a.py:3", "no timeout", "add one"),
                          ("docs/C.md", "no test", "add one")])
        self.assertEqual(review.remarks, [("B.md:1", "a long name")])

    def test_none_is_a_review_with_nothing_in_it(self):
        self.assertEqual(self.read("`none`"), review_findings.Review([], []))

    def test_a_review_with_nothing_the_grammar_reads_is_none(self):
        self.assertIsNone(self.read("Looks fine to me."))
        self.assertIsNone(self.read())

    def test_a_grade_or_a_verdict_refuses_the_review(self):
        # Refused, the review is still one: the model answered.
        for line in ("should | a.py:3 | x", "Nit | a.py:3 | x",
                     "VERDICT: MERGE", "**Verdict:** FIX", "## 2. VERDICT",
                     "**should** | a.py:3 | x", "`Nit` | a.py:3 | x",
                     "[nit] | a.py:3 | x", "_nit_ | a.py:3 | x",
                     "(1) should | a.py:3 | x", "**Verdict.** FIX"):
            with self.subTest(line=line):
                self.assertRefused(self.read("none", line))

    def test_a_severity_scale_is_a_grade(self):
        # In capitals a scale's word would otherwise name a file, as
        # LICENSE does.
        for line in ("HIGH | a.py:3 | x", "CRITICAL | a.py:3 | x",
                     "Minor | a.py:3 | x", "NOTE | a.py:3 | x"):
            with self.subTest(line=line):
                self.assertRefused(self.read(line))

    def test_a_label_before_a_place_is_a_grade(self):
        # The prompts ask "blocking or non-blocking"; a label in capitals
        # before the file it names is a grade, not a file.
        for line in ("BLOCKING | a.py:3 | x", "Non-blocking | a.py:3 | x",
                     "NON-BLOCKING | a.py:3 | x", "P1 | a.py:3 | x",
                     "SEV2 | docs/b.md | x"):
            with self.subTest(line=line):
                self.assertRefused(self.read(line))

    def test_a_name_in_capitals_before_text_is_a_file(self):
        self.assertEqual(self.read("LICENSE | no year | add it"),
                         review_findings.Review(
                             [("LICENSE", "no year", "add it")], []))

    def test_an_indented_verdict_after_a_finding_refuses(self):
        review = self.read("a.py:3 | no timeout | add one",
                           "  VERDICT: FIX")
        # Joined to the finding, the line would refuse nothing.
        self.assertRefused(review)

    def test_a_file_keeps_the_marks_it_starts_with(self):
        review = self.read(
            ".bazelrc | no --config | add one", "LICENSE | no year | add it",
            "../x.py:2 | outside | move it", "__init__.py:3 | x | y",
            "- _x.py:1 | x | y", "2. (a).py | x | y")
        self.assertEqual([f[0] for f in review.findings],
                         [".bazelrc", "LICENSE", "../x.py:2",
                          "__init__.py:3", "_x.py:1", "(a).py"])

    def test_a_table_row_is_outside_the_grammar(self):
        # A markdown table's row is no finding, even one that names a file.
        self.assertIsNone(self.read("| tools/a.py:3 | timeout handled | - |"))

    def test_a_finding_without_its_fix_still_blocks(self):
        self.assertEqual(self.read("a.py:3 | no timeout").findings,
                         [("a.py:3", "no timeout", None)])

    def test_a_remark_without_its_text_has_none(self):
        self.assertEqual(self.read("remark | a.py:3").remarks,
                         [("a.py:3", None)])

    def test_a_refused_review_keeps_no_findings(self):
        # Refused, the review says nothing the tooling reads.
        self.assertRefused(self.read("a.py:3 | no timeout | add one",
                                     "remark | b.py | c",
                                     "should | a.py:4 | x"))

    def test_a_file_named_verdict_is_no_verdict_line(self):
        review = self.read("verdict.py:3 | no timeout | add one",
                           "Verdict/a.py | x | y", "verdict-check.py | x | y")
        self.assertIsInstance(review, review_findings.Review)
        self.assertEqual([f[0] for f in review.findings],
                         ["verdict.py:3", "Verdict/a.py", "verdict-check.py"])

    def test_an_indented_line_continues_the_finding_before_it(self):
        review = self.read("a.py:3 | no", "  timeout | add", "  one",
                           "remark | b.py | c")
        self.assertEqual(review.findings,
                         [("a.py:3", "no timeout", "add one")])


if __name__ == "__main__":
  unittest.main()
