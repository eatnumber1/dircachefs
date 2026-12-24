#!/bin/sh
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Self-check of the coverage gate (step 8.1, 26.1 rule): the real
# coverage_gate.sh over canned lcovs against a canned baseline (lines 80.00,
# branches 50.00): below it fails with the numbers, equal and within the 0.1
# tolerance pass, 0.1 above passes with a NOTE naming the new baseline (a rise
# must not turn a push red) and appends it to $GITHUB_STEP_SUMMARY, a drop
# on either metric fails, bench/ and tools/ records and headers do not count.
set -eu

gate=$1
dir=$2

expect() { # expect pass|fail <lcov> [pattern]
	want=$1
	file=$dir/$2
	if out=$(sh "$gate" "$file" "$dir/baseline.txt" 2>&1); then got=pass; else got=fail; fi
	if [ "$got" != "$want" ]; then
		echo "FAIL: $2: expected $want, got $got:" >&2
		echo "$out" >&2
		exit 1
	fi
	if [ -n "${3:-}" ] && ! echo "$out" | grep -q -- "$3"; then
		echo "FAIL: $2: output lacks '$3':" >&2
		echo "$out" >&2
		exit 1
	fi
}

expect fail below.lcov "lines 79.90 (baseline 80.00)"
expect fail below_branches.lcov "branches 49.90 (baseline 50.00)"
expect pass equal.lcov "ok: lines 80.00"
expect pass within_tolerance.lcov "ok: lines 80.05"
expect pass above_lines.lcov "NOTE: coverage rose.*raise dcfs/coverage_baseline.txt to 80.10 / 50.00"
expect pass above_branches.lcov "NOTE: coverage rose.*raise dcfs/coverage_baseline.txt to 80.00 / 50.10"
# A value with a third decimal of 5 or more (2411/3000 is 80.3667, 1505/3000 is
# 50.1667): the value the gate prints for the run is the value the note names
# for the baseline, so the run's citation (`Coverage-run:`) and the raise are
# one number (the check at merge compares them exactly), never the value
# truncated instead of rounded.
expect pass above_thirds.lcov "ok: lines 80.37 (baseline 80.00), branches 50.17"
expect pass above_thirds.lcov "baseline.txt to 80.37 / 50.17"
if sh "$gate" "$dir/above_thirds.lcov" "$dir/baseline.txt" 2>&1 |
	grep -q -e "80\.36" -e "50\.16"; then
	echo "FAIL: above_thirds.lcov: the gate names a truncated value" >&2
	exit 1
fi
# One metric up by 0.2 and the other down: a drop fails, and the note is
# still printed for the rise.
expect fail above_both_low_one.lcov "fell below the baseline"
fix="; fix: cover the change with tests; the baseline is never lowered, "
fix="${fix}see docs/rules/style/never-lower-coverage.md"
expect fail above_both_low_one.lcov "$fix"
expect fail above_both_low_one.lcov "raise dcfs/coverage_baseline.txt to 80.20 / 50.00"
# The note also goes to the CI job summary.
summary=$(mktemp)
GITHUB_STEP_SUMMARY=$summary sh "$gate" "$dir/above_lines.lcov" "$dir/baseline.txt" >/dev/null 2>&1
if ! grep -q "to 80.10 / 50.00" "$summary"; then
	echo "FAIL: the NOTE is not in GITHUB_STEP_SUMMARY" >&2
	exit 1
fi
rm -f "$summary"
# A branch count of 2^32-1 is llvm-cov's reading of a negative difference of
# two counters (step 26.14c, docs/coverage.md), not a count: the gate fails
# naming the branch instead of counting it as taken; a large real count, such
# as the 2,454,216,170 comparisons of the kernel's analysis in
# tools/fuse_extract (CI run 51606385800), is a count.
expect fail artifact_count.lcov "dcfs/a.cc:863 branch 1.2 count 4294967295"
expect pass large_count.lcov "ok: lines 80.00"
# A test's own source (dcfs/*_test.cc) and dcfs/testonly/ are not code under
# measure: the baseline report lists them with their lines and no hits (host
# tests' LLVM lcov, .bazelrc), and counting them read 36.47% (run 50696102686)
# where the same report is 97.98% without them. cov-lcov.sh leaves them out of
# the guest reports for the same reason.
expect pass test_sources.lcov "ok: lines 80.00"
# bench/ and tools/ are reported, not gated; dcfs headers do not count.
expect pass equal.lcov "bench: lines 1/100"
expect pass equal.lcov "tools: lines 2/100"
