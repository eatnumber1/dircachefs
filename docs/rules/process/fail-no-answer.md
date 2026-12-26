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

When a check does not decide, a tool must not report a pass or a verdict. When
a check has no input, the check must fail.

<!-- background -->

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
verdict each; only checks that exist today are listed under it. One exists
(the evidence check of the pre-merge record went with that record, russ,
2026-12-19: "Delete it"). The CI test driver (`//tools:ci_test_driver`) exits
1 when the listing of a shard fails or is empty, and never runs `bazel test` on
it
(`listing_is_empty` and `query_fails` in `tools/ci_driver_cases.cc`). The
planned check is F230 (test_first: zero selected targets is no answer). Each
check's failure message names this file.
