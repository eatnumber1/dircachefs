---
id: rule-fail-no-answer
kind: local
mechanized: none
audience: [author, correctness, orchestrator]
strength: rule
section: fail-no-answer
order: 10
layout: block
title: A check that fails gives no answer
index: process
index_order: 746
index_text: A check that fails gives no answer, and a check that did not run, or ran on nothing, gives no answer either (russ, 2026-10-24: "I agree. Do it."; russ, 2026-10-30: "OK").
---

**A check that fails gives no answer.** A check that didn't run, or ran on
nothing, gives no answer either. A pass is an answer only when the check ran
over its input and decided.

Why: russ, 2026-10-24, on a check that could not tell whether a path exists:
"A failure to check whether a path exists does not mean that the path does not
exist ... I agree. Do it." russ, 2026-10-30: "OK", extending the rule to a check
that did not run or ran on nothing. Four cases from 2026-10-29 are that failure,
each a degenerate input read as a pass or a verdict: test.sh passed an empty
listing (CI's full job passed with zero targets from 2026-10-23, F299);
test_first reported "every test passed" when a size filter dropped them all;
--sizes without --shard silently filtered to small; and a missing completion
marker was read as a review failure.

Scope: verdicts, meaning what a check reports where a wrong answer silently
lets something through: gates, test results, review verdicts, and evidence of a
pass.

How to apply: a verdict function's tests enumerate its degenerate inputs (empty,
zero, missing, an error, all filtered, didn't run), and each of them yields "no
answer", never a pass.

`mechanized: none`: the rule's scope is every verdict, and a check covers one
verdict each; only checks that exist today are listed under it. One exists: the
evidence check of the pre-merge record (`tools/agents/premerge.py`, `problem`,
used by `merge_lane`; `tools/agents/README.md`, "The pre-merge record"). It
refuses an empty listing, results that are not the listing (a cached result
counts as a result: "Executed 0 out of 19 tests: 19 tests pass" is 19), a
record without its completion marker, a record of another tree and a record it
cannot read, each with its own test in `premerge_test` and `merge_lane_test`.
For a merge that changes C++ it also refuses the diff-coverage part of the
record (`premerge.coverage_problem`): a missing, unfinished or unreadable part
(`coverage_missing`), one taken on another tree or range (`coverage_stale`), a
changed non-test `.cc` that the report has no record of (`no_lcov_record`),
uncovered changed lines (`uncovered`), a tool or run error (`coverage_error`)
and deferred coverage, which has no verifier yet (`coverage_deferred`). Its
refusal message names this file and the shape. Two more exist. test.sh
(`.github/ci/test.sh`) exits 1 when the listing of a shard fails or is empty,
and never runs `bazel test` on it (`tools/agents/test_sh_listing_test.py`).
The evidence of a large-tier pass (`tools/agents/large_tier.py`, `problem`,
used by `merge_lane`) refuses a log that lists no test (`empty`), results that
are not the listing (`count_mismatch`, a cached result counting as one), no
summary of a run in which every test passed (`no_marker`), no result of a large
or enormous test (`no_large_result`), a run of a shard of the tier or of
other sizes (`partial`) and a record it cannot read
(`unparseable`), with a test of each in `merge_lane_test`. The planned check is
F230 (test_first: zero selected targets is no answer). Each check's failure
message names this file.
