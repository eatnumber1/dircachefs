# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests of diff_coverage_check.py, the diff-coverage check (step 25.39a).

The check reads Bazel's combined lcov, the `git diff -U0` of a commit range
and the exemption table of docs/coverage.md. It must refuse, naming file,
line and branch, every added or touched line that has no hit and every
branch of such a line that was never taken; accept a changed line that is
covered, one that is listed with a reason, and an uncovered line the change
did not touch; and refuse an exemption table it cannot read. The fixtures in
testdata/ are the committed self-check of the gate.
"""

import io
import os
import unittest

import diff_coverage_check

HERE = os.path.dirname(os.path.abspath(__file__))
DATA = os.path.join(HERE, "testdata")
REAL_DOCS_COVERAGE = os.path.join(HERE, "..", "..", "docs", "coverage.md")


def data(name):
    return os.path.join(DATA, name)


def read(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


def check(diff, exemptions="exemptions.md", lcov="coverage.lcov", extra=()):
    out = io.StringIO()
    status = diff_coverage_check.main(
        ["--lcov", data(lcov), "--diff", data(diff),
         "--exemptions", data(exemptions)] + list(extra), out)
    return status, out.getvalue()


class ChangedLinesTest(unittest.TestCase):
    def test_added_and_modified_lines_with_their_numbers_and_text(self):
        changed = diff_coverage_check.changed_lines(read(data("covered.diff")))
        self.assertEqual(changed, {
            "dcfs/widget.cc": [
                (10, "  int x = 2;"),
                (14, "  // a comment line has no hit and no branch"),
                (15, "  if (x > 1) {"),
                (16, "  }"),
            ]})

    def test_a_hunk_header_without_a_count_is_one_line(self):
        changed = diff_coverage_check.changed_lines(
            read(data("uncovered_branch.diff")))
        self.assertEqual(changed, {"dcfs/widget.cc": [(12, "  if (flag) {")]})

    def test_a_deletion_adds_no_line(self):
        self.assertEqual(
            diff_coverage_check.changed_lines(read(data("deleted.diff"))), {})

    def test_a_new_file_lists_every_line(self):
        changed = diff_coverage_check.changed_lines(read(data("new_file.diff")))
        self.assertEqual([n for n, _ in changed["dcfs/fresh.cc"]], [1, 2, 3])

    def test_added_text_that_looks_like_a_file_header_is_text(self):
        changed = diff_coverage_check.changed_lines(
            read(data("plus_plus.diff")))
        self.assertEqual(changed, {
            "dcfs/widget.cc": [(11, "++ not a header"),
                               (12, "--- not a header either")]})

    def test_a_quoted_file_name_is_refused_not_skipped(self):
        with self.assertRaisesRegex(ValueError, "quoted"):
            diff_coverage_check.changed_lines(
                '+++ "b/dcfs/a\\tb.cc"\n@@ -0,0 +1 @@\n+int x;\n')

    def test_a_name_with_a_trailing_tab_is_the_name(self):
        changed = diff_coverage_check.changed_lines(
            "+++ b/dcfs/a b.cc\t\n@@ -0,0 +1 @@\n+int x;\n")
        self.assertEqual(changed, {"dcfs/a b.cc": [(1, "int x;")]})

    def test_an_empty_diff_changes_nothing(self):
        self.assertEqual(diff_coverage_check.changed_lines(""), {})


class ExemptionsTest(unittest.TestCase):
    def test_only_the_table_under_the_exempt_heading_is_read(self):
        self.assertEqual(
            diff_coverage_check.load_exemptions(read(data("exemptions.md"))), [
                ("dcfs/widget.cc", "Unreachable()",
                 "the kernel never returns this"),
                ("dcfs/widget.cc", "a | b",
                 "an escaped pipe belongs to the cell"),
                ("dcfs/fresh.cc", "(no coverage record)",
                 "linked only into a binary no test runs"),
            ])

    def test_an_empty_table_lists_nothing(self):
        self.assertEqual(
            diff_coverage_check.load_exemptions(
                read(data("noexemptions.md"))), [])

    def test_a_row_without_a_reason_is_refused_with_its_line(self):
        with self.assertRaisesRegex(ValueError, r"line 5.*reason"):
            diff_coverage_check.load_exemptions(read(data("no_reason.md")))

    def test_a_document_without_the_section_is_refused(self):
        with self.assertRaisesRegex(ValueError, "Exempt changed lines"):
            diff_coverage_check.load_exemptions(read(data("no_section.md")))

    def test_the_real_coverage_md_has_a_readable_table(self):
        diff_coverage_check.load_exemptions(read(REAL_DOCS_COVERAGE))


class GateTest(unittest.TestCase):
    def test_covered_changes_pass(self):
        status, out = check("covered.diff")
        self.assertEqual((status, out.splitlines()[-1]), (
            0, "diff_coverage: ok: 4 changed lines checked, none uncovered"))

    def test_an_uncovered_new_branch_is_refused_naming_line_and_branch(self):
        status, out = check("uncovered_branch.diff")
        self.assertEqual(status, 1)
        self.assertIn(
            "dcfs/widget.cc:12: branch 0.1 was never taken: "
            "  if (flag) {", out.splitlines())
        # The branch that was taken is not named.
        self.assertNotIn("branch 0.0", out)

    def test_an_uncovered_touched_line_is_refused(self):
        status, out = check("uncovered_line.diff")
        self.assertEqual(status, 1)
        self.assertIn("dcfs/widget.cc:11: line has no hit:   return 1;",
                      out.splitlines())

    def test_a_branch_of_a_block_that_never_ran_is_refused(self):
        status, out = check("dead_block.diff")
        self.assertEqual(status, 1)
        for want in ("dcfs/widget.cc:20: line has no hit:",
                     "dcfs/widget.cc:20: branch 0.0 was never taken:",
                     "dcfs/widget.cc:20: branch 0.1 was never taken:"):
            self.assertIn(want, out)

    def test_test_sources_are_not_judged(self):
        # Since --experimental_generate_llvm_lcov, Bazel's report carries a
        # record for every instrumented source, test sources included, with
        # real line counts; a test line the coverage run did not execute is
        # not a finding, as coverage_gate.cc leaves test sources out too.
        changed = {
            "dcfs/widget_test.cc": [(3, "  helper();")],
            "dcfs/testonly/fake.cc": [(4, "  return 0;")],
            "dcfs/widget.cc": [(5, "  return 1;")],
        }
        coverage = {name: {("line", number): 0}
                    for name, lines in changed.items()
                    for number, _ in lines}
        found, checked = diff_coverage_check.findings(changed, coverage)
        self.assertEqual(
            [(name, number) for name, number, _, _ in found],
            [("dcfs/widget.cc", 5)])
        self.assertEqual(checked, 1)

    def test_a_header_line_is_checked_too(self):
        status, out = check("header.diff")
        self.assertEqual(status, 1)
        self.assertIn("dcfs/widget.h:5: line has no hit:", out)

    def test_a_listed_line_passes_with_its_reason_printed(self):
        status, out = check("listed.diff")
        self.assertEqual(status, 0)
        self.assertIn("dcfs/widget.cc:11: listed in docs/coverage.md: "
                      "the kernel never returns this", out)

    def test_an_exemption_is_exactly_for_its_file_and_text(self):
        status, out = check("listed.diff", exemptions="noexemptions.md")
        self.assertEqual(status, 1)
        self.assertIn("dcfs/widget.cc:11: line has no hit:", out)

    def test_an_escaped_pipe_in_a_listed_text_matches(self):
        status, _ = check("escaped_pipe.diff")
        self.assertEqual(status, 0)

    def test_an_uncovered_line_the_change_did_not_touch_is_not_named(self):
        status, out = check("untouched.diff")
        self.assertEqual(status, 0)
        self.assertNotIn("dcfs/widget.cc:11", out)

    def test_a_deletion_passes(self):
        status, _ = check("deleted.diff")
        self.assertEqual(status, 0)

    def test_a_new_file_the_report_does_not_know_is_refused(self):
        status, out = check("new_file.diff", exemptions="noexemptions.md")
        self.assertEqual(status, 1)
        self.assertIn("dcfs/fresh.cc: no coverage record", out)

    def test_a_new_file_without_a_record_can_be_listed(self):
        status, _ = check("new_file.diff")
        self.assertEqual(status, 0)

    def test_docs_tests_python_and_generated_files_are_not_checked(self):
        status, out = check("outside.diff", exemptions="noexemptions.md")
        self.assertEqual(status, 0)
        self.assertIn("0 changed lines checked", out)

    def test_a_prefix_narrows_the_files_checked(self):
        status, _ = check("uncovered_line.diff", extra=["--prefix", "bench/"])
        self.assertEqual(status, 0)

    def test_the_lines_the_unchanged_rows_list_are_no_changed_lines(self):
        changed = diff_coverage_check.changed_lines(
            read(data("uncovered_line.diff")))
        rows = "file 1 dcfs/widget.cc\nunchanged 11 dcfs/widget.cc\n"
        self.assertEqual(diff_coverage_check.drop_unchanged(changed, rows), {})
        for other in ("unchanged 12 dcfs/widget.cc\n",
                      "unchanged 11 dcfs/other.cc\n", "file 1 dcfs/widget.cc\n",
                      ""):
            self.assertEqual(
                diff_coverage_check.drop_unchanged(changed, other), changed)

    def test_a_bad_unchanged_row_is_refused(self):
        for row in ("unchanged x dcfs/widget.cc", "unchanged 11"):
            with self.assertRaises(ValueError):
                diff_coverage_check.drop_unchanged({}, row)

    def test_an_empty_diff_passes(self):
        status, out = check("empty.diff", lcov="empty.diff")
        self.assertEqual(status, 0)
        self.assertIn("0 changed lines checked", out)

    def test_an_empty_report_refuses_a_changed_cc_outside_dcfs(self):
        status, out = check("tools_cc.diff", lcov="empty.diff")
        self.assertEqual(status, 1)
        self.assertIn("tools/check.cc: no coverage record", out)

    def test_a_changed_tools_cc_with_no_record_is_refused(self):
        # The report has no record of tools/check.cc: no instrumented binary
        # links it, so none of its lines ran. Skipped silently, a per-merge
        # run on too few tests passed (the cost note, "The fail-open
        # case").
        status, out = check("tools_cc.diff")
        self.assertEqual(status, 1)
        self.assertIn("tools/check.cc: no coverage record", out)
        self.assertIn("files 1)", out.splitlines()[-1])

    def test_a_changed_bench_cc_with_no_record_is_refused(self):
        status, out = check("bench_cc.diff")
        self.assertEqual(status, 1)
        self.assertIn("bench/run.cc: no coverage record", out)

    def test_a_changed_tools_cc_with_no_record_can_be_listed(self):
        status, out = check("tools_cc.diff", exemptions="exempt_tools_cc.md")
        self.assertEqual(status, 0)
        self.assertIn("tools/check.cc: listed in docs/coverage.md", out)

    def test_a_proof_only_source_with_no_record_passes_without_a_row(self):
        status, out = check("proof_only_new.diff", exemptions="noexemptions.md")
        self.assertEqual(status, 0, out)
        self.assertIn("tools/parser_proof/proof_only/harness_x.cc", out)
        self.assertIn("a source only proofs run", out)

    def test_a_proof_only_source_with_a_record_is_judged_by_it(self):
        status, out = check("proof_only_seen.diff",
                            exemptions="noexemptions.md",
                            lcov="proof_only.lcov")
        self.assertEqual(status, 1)
        self.assertIn("proof_only/seen.cc:3: line has no hit", out)

    def test_a_source_with_no_record_beside_proof_only_is_refused(self):
        status, out = check("proof_only_outside.diff",
                            exemptions="noexemptions.md")
        self.assertEqual(status, 1)
        self.assertIn("tools/parser_proof/harness_x.cc: no coverage record",
                      out)

    def test_a_no_record_file_is_listed_when_rows_match_every_line(self):
        # A line row exempts a changed line of a file that has a record, so
        # rows that match every changed line of a file with none clear it
        # too; one unmatched line still refuses the file (the next test).
        status, out = check("tools_cc_two_lines.diff",
                            exemptions="exempt_tools_cc_lines.md")
        self.assertEqual(status, 0)
        self.assertIn("tools/check.cc: listed in docs/coverage.md: a "
                      "comment; a main that no test links\n", out)

    def test_a_reason_two_rows_share_is_printed_once(self):
        status, out = check("tools_cc_two_lines.diff",
                            exemptions="exempt_tools_cc_same_reason.md")
        self.assertEqual(status, 0)
        self.assertIn("tools/check.cc: listed in docs/coverage.md: a line "
                      "no test runs\n", out)

    def test_a_no_record_file_with_one_unmatched_line_is_refused(self):
        status, out = check("tools_cc_two_lines.diff",
                            exemptions="exempt_tools_cc_one_line.md")
        self.assertEqual(status, 1)
        self.assertIn("tools/check.cc: no coverage record", out)

    def test_a_test_source_with_no_record_is_not_demanded(self):
        # A test is run, not measured as code under test.
        status, out = check("test_cc.diff")
        self.assertEqual(status, 0)
        self.assertIn("0 changed lines checked", out)

    def test_a_changed_header_with_no_record_is_not_demanded(self):
        # A header's lines have a record in the object that includes it.
        status, _ = check("header.diff", lcov="empty.diff")
        self.assertEqual(status, 0)

    def test_an_uncovered_changed_c_line_is_refused(self):
        # The guest helpers under tools/ (testutil.c, waitexit.c, fhtest.c)
        # are instrumented C, and their records reach the report (F4022).
        status, out = check("helper_c_uncovered.diff")
        self.assertEqual(status, 1)
        self.assertIn("tools/helper.c:7: line has no hit:   return Helper();",
                      out.splitlines())

    def test_a_covered_changed_c_line_passes(self):
        status, out = check("helper_c_covered.diff")
        self.assertEqual((status, out.splitlines()[-1]), (
            0, "diff_coverage: ok: 1 changed lines checked, none uncovered"))

    def test_a_changed_c_file_with_no_record_is_refused(self):
        # A helper that lost its instrumentation must not go unjudged.
        status, out = check("orphan_c.diff")
        self.assertEqual(status, 1)
        self.assertIn("tools/orphan.c: no coverage record", out)

    def test_the_kernel_bug_reproducers_are_not_judged(self):
        # tools/kernel_bugs/*/*.c are run by hand against a kernel (their
        # manual guest tests expect the kernel to fail), in no coverage
        # object: out of scope, stated in docs/coverage.md.
        status, out = check("kernel_bug_c.diff")
        self.assertEqual(status, 0)
        self.assertIn("0 changed lines checked", out)

    def test_a_diff_with_no_report_is_refused(self):
        status, out = check("uncovered_line.diff", lcov="empty.diff")
        self.assertEqual(status, 1)
        self.assertIn("no coverage record", out)

    def test_an_unreadable_exemption_table_is_a_usage_error(self):
        status, out = check("covered.diff", exemptions="no_reason.md")
        self.assertEqual(status, 2)
        self.assertIn("no_reason.md", out)

    def test_a_missing_input_is_a_usage_error(self):
        status, _ = check("nonexistent.diff")
        self.assertEqual(status, 2)

    def test_a_summary_counts_the_findings(self):
        _, out = check("dead_block.diff")
        self.assertEqual(
            out.splitlines()[-1],
            "diff_coverage: FAIL: 3 uncovered (lines 1, branches 2, files 0) "
            "among 1 changed lines; cover them, or list each in "
            "docs/coverage.md under \"Exempt changed lines\" with its reason")


if __name__ == "__main__":
    unittest.main()
