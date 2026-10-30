# SPDX-License-Identifier: MIT
"""Tests for large_tier.py: the reading of the log of a large-tier run and the
evidence check of its record. merge_lane_test runs both through the recording
command and the gate, over the logs of testdata/."""

import unittest

import large_tier

COMMIT = "0123456789abcdef" * 2 + "01234567"
LISTING = ("test.sh: shard 0/1 of sizes large,enormous: 3 test targets\n"
           "test.sh: listed large //t:a\n"
           "test.sh: listed large //t:b\n"
           "test.sh: listed enormous //e:c\n")
RESULTS = ("//t:a                                    PASSED in 1.0s\n"
           "//t:b                                    (cached) PASSED in 2.0s\n"
           "//e:c                                    PASSED in 3.0s\n")
SUMMARY = "\nExecuted 2 out of 3 tests: 3 tests pass.\n"


def record(**changes):
    body = {"commit": COMMIT, "date": "2026-10-30T00:00:00Z", "marker": True,
            "listed": 3, "executed": 3, "unmatched": 0, "shard": "0/1",
            "sizes": ["large", "enormous"],
            "tests": {"large": {"executed": 1, "cached": 1},
                      "enormous": {"executed": 1, "cached": 0}}}
    body.update(changes)
    return body


class ReadLogTest(unittest.TestCase):

    def test_a_log_is_read_into_the_counts_per_size(self):
        self.assertEqual(large_tier.read_log(LISTING + RESULTS + SUMMARY), {
            "listed": 3, "executed": 3, "unmatched": 0, "marker": True,
            "shard": "0/1", "sizes": ["large", "enormous"],
            "tests": {"large": {"executed": 1, "cached": 1},
                      "enormous": {"executed": 1, "cached": 0}}})

    def test_the_header_gives_the_shard_and_the_sizes(self):
        evidence = large_tier.read_log(LISTING.replace(
            "shard 0/1 of sizes large,enormous",
            "shard 1/3 of sizes small,large") + RESULTS + SUMMARY)

        self.assertEqual((evidence["shard"], evidence["sizes"]),
                         ("1/3", ["small", "large"]))

    def test_a_log_without_the_header_has_no_shard(self):
        evidence = large_tier.read_log(
            LISTING.split("\n", 1)[1] + RESULTS + SUMMARY)

        self.assertEqual((evidence["shard"], evidence["sizes"]), (None, []))

    def test_two_different_headers_are_no_shard(self):
        evidence = large_tier.read_log(
            LISTING.replace("shard 0/1", "shard 1/3") + LISTING + RESULTS
            + SUMMARY)

        self.assertEqual((evidence["shard"], evidence["sizes"]), (None, []))

    def test_a_cached_summary_is_every_listed_test(self):
        text = LISTING + RESULTS.replace("PASSED in 1.0s", "(cached) PASSED") \
            + "\nExecuted 0 out of 3 tests: 3 tests pass.\n"

        evidence = large_tier.read_log(text)

        self.assertEqual((evidence["executed"], evidence["marker"]), (3, True))

    def test_the_canonical_label_of_a_result_is_the_listed_one(self):
        text = LISTING + RESULTS.replace("//t:a", "@@//t:a") + SUMMARY

        evidence = large_tier.read_log(text)

        self.assertEqual((evidence["unmatched"], evidence["executed"]), (0, 3))

    def test_a_result_that_was_not_listed_has_the_size_unknown(self):
        evidence = large_tier.read_log(
            LISTING.replace("test.sh: listed enormous //e:c\n", "")
            + RESULTS + SUMMARY)

        self.assertEqual(evidence["unmatched"], 1)
        self.assertEqual(evidence["tests"]["unknown"],
                         {"executed": 1, "cached": 0})

    def test_a_listed_test_without_a_result_is_unmatched(self):
        evidence = large_tier.read_log(
            LISTING + RESULTS.replace("//e:c  ", "//e:d  ") + SUMMARY)

        # //e:c is listed and has no result, //e:d has a result and no listing.
        self.assertEqual((evidence["listed"], evidence["executed"],
                          evidence["unmatched"]), (3, 3, 2))

    def test_a_summary_with_a_failure_or_a_skip_is_no_marker(self):
        for ending in ("Executed 3 out of 3 tests: 2 tests pass and 1 fails "
                       "locally.", "Executed 2 out of 3 tests: 2 tests pass "
                       "and 1 was skipped.", "Executed 3 out of 3 tests: "
                       "3 tests pass and 1 was flaky.", ""):
            evidence = large_tier.read_log(LISTING + RESULTS + ending + "\n")
            self.assertFalse(evidence["marker"], ending)

    def test_a_summary_that_counts_another_number_of_passes_is_no_marker(self):
        evidence = large_tier.read_log(
            LISTING + RESULTS + "Executed 3 out of 4 tests: 3 tests pass.\n")

        self.assertFalse(evidence["marker"])

    def test_a_single_test_is_a_summary_too(self):
        evidence = large_tier.read_log(
            "test.sh: listed large //t:a\n//t:a   PASSED in 1.0s\n"
            "\nExecuted 1 out of 1 test: 1 test passes.\n")

        self.assertTrue(evidence["marker"])

    def test_a_test_that_did_not_pass_clears_the_marker(self):
        for status in ("FAILED in 1.0s", "TIMEOUT in 9.0s", "NO STATUS",
                       "FLAKY, failed in 1 out of 3 in 3.0s", "SKIPPED",
                       "(cached) FAILED in 1.0s"):
            text = LISTING + RESULTS.replace("PASSED in 1.0s", status) \
                + SUMMARY

            evidence = large_tier.read_log(text)

            self.assertFalse(evidence["marker"], status)
            self.assertEqual(evidence["executed"], 2, status)

    def test_other_lines_are_not_read(self):
        noise = ("INFO: Found 3 test targets...\n"
                 "//t:a: warning: something PASSED\n"
                 "Analyzing: 3 targets (1 packages loaded)\n"
                 "test.sh: listed huge //t:z\n"
                 "test.sh: listed large\n")

        self.assertEqual(
            large_tier.read_log(noise + LISTING + RESULTS + SUMMARY),
            large_tier.read_log(LISTING + RESULTS + SUMMARY))

    def test_an_empty_log_shows_nothing(self):
        self.assertEqual(large_tier.read_log(""), {
            "listed": 0, "executed": 0, "unmatched": 0, "marker": False,
            "shard": None, "sizes": [], "tests": {}})


class ProblemTest(unittest.TestCase):

    def test_a_pass_has_no_problem(self):
        self.assertIsNone(large_tier.problem(record()))

    def test_every_shape_of_no_answer_has_a_problem_naming_it(self):
        small = {"small": {"executed": 3, "cached": 0}}
        for body, shape in (
                (record(listed=0, executed=0, tests={}), "empty"),
                (record(marker=False), "no_marker"),
                (record(marker=1), "no_marker"),
                (record(executed=2), "count_mismatch"),
                (record(unmatched=1), "count_mismatch"),
                (record(tests=small), "no_large_result"),
                (record(shard="1/3"), "partial"),
                (record(shard="0/3"), "partial"),
                (record(shard=None), "partial"),
                (record(sizes=["large"]), "partial"),
                (record(sizes=["enormous", "small"]), "partial"),
                (record(sizes=[]), "partial"),
                (record(shard=1), "unparseable"),
                (record(sizes="large,enormous"), "unparseable"),
                (record(sizes=["large", 3]), "unparseable"),
                ({k: v for k, v in record().items() if k != "shard"},
                 "unparseable"),
                (record(tests={"large": {"executed": 3, "cached": 3}}),
                 "unparseable"),
                (record(tests="unknown"), "unparseable"),
                (record(tests={"large": 3}), "unparseable"),
                (record(listed=-1), "unparseable"),
                (record(listed=True), "unparseable"),
                (record(unmatched=None), "unparseable"),
                (record(commit="abc"), "unparseable"),
                (record(commit=None), "unparseable"),
                ({"commit": COMMIT}, "unparseable"),
                ([], "unparseable"),
                ("x", "unparseable")):
            why = large_tier.problem(body)

            self.assertIsNotNone(why, body)
            self.assertEqual(why.reason, shape, body)
            self.assertIn("shape `%s`" % shape, why)
            self.assertIn("docs/rules/process/fail-no-answer.md", why)

    def test_the_order_is_empty_before_no_marker(self):
        # A log with no listing says that first, whatever else it lacks.
        why = large_tier.problem(
            record(listed=0, executed=0, tests={}, marker=False))

        self.assertEqual(why.reason, "empty")

    def test_the_order_is_empty_before_partial(self):
        # A log of an older command, with no listing and no header.
        why = large_tier.problem(record(
            listed=0, executed=0, tests={}, shard=None, sizes=[]))

        self.assertEqual(why.reason, "empty")

    def test_the_sizes_may_be_in_any_order_and_have_more(self):
        self.assertIsNone(large_tier.problem(record(
            sizes=["small", "enormous", "medium", "large"])))

    def test_one_large_result_is_enough_and_cached_counts(self):
        self.assertIsNone(large_tier.problem(record(
            listed=2, executed=2,
            tests={"small": {"executed": 1, "cached": 0},
                   "enormous": {"executed": 0, "cached": 1}})))

    def test_the_shapes_are_the_ones_of_the_module(self):
        with self.assertRaises(AssertionError):
            large_tier.Problem("stale_tree", "x")  # premerge's, not this

    def test_the_summary_line_counts_the_sizes(self):
        self.assertEqual(
            large_tier.summary(record()),
            "3 listed, 3 results (enormous 1 executed 0 cached, "
            "large 1 executed 1 cached)")


if __name__ == "__main__":
    unittest.main()
