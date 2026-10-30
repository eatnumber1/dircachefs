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

**A check that fails gives no answer, and neither does a check that did not run
or ran on nothing.** A check's verdict is a pass only when the check ran over
its input and decided. A failure to run, a failure to decide, an empty input (an
empty listing, zero targets) gives no answer, and a pass cannot be read from it.

Why: russ, 2026-10-24, on a check that could not tell whether a path exists:
"A failure to check whether a path exists does not mean that the path does not
exist ... I agree. Do it." russ, 2026-10-30: "OK", to extending the rule to a
check that did not run or ran on nothing. CI's full job passed with zero test
targets on every run since 2026-10-23 (F299), which is that case.

Scope: verdicts, meaning what a check reports. No check of today is mechanized
under this rule: `mechanized: none` until one exists. The planned checks are
F299 (test.sh fails on an empty or failed listing), F230, and the completion
marker (a read-only foreman run that ends without its completion marker gives no
verdict). Each such check's failure message names this file.

How to apply: a check reports pass only when it ran over its input and decided.
An empty input is a failure, not a pass. A failure message names this file, so
that the reader knows the check gave no answer.
