---
id: rule-coverage-baseline
kind: local
mechanized: [//tools:coverage_gate_self_check_test, //tools:gated_files_test, //tools:history_gate_test]
audience: [orchestrator]
strength: rule
section: coverage-baseline
order: 10
layout: bullet
title: Coverage baseline
index: tests
index_order: 120
index_with: never-lower-coverage
---

Never lower `dcfs/coverage_baseline.txt`; a raise merges only with a commit
line `Coverage-run: lines X branches Y (CI run ID or URL)` that cites a run
with those values, to two decimals.

<!-- background -->

Coverage baseline (russ, 2026-10-08, 2026-10-11): the gate fails on drops
only; a rise prints the suggested bump. **Never lower the coverage baseline**
(russ, 2026-10-11: "You must not lower the coverage baseline. That's why it
exists. Only ever increase it."). If a change would drop coverage, write tests
to keep or raise the floor; never lower `dcfs/coverage_baseline.txt`.

A raise needs no per-change approval of russ's: a change to
`dcfs/coverage_baseline.txt` merges only if every value is greater than or
equal to the old value and a coverage run whose values equal every value
that changed is cited in the merge record (russ, 2026-10-27 ~22:15 PDT:
"Yes", to the proposal that a measured raise of `dcfs/coverage_baseline.txt`
needs no per-change approval under a mechanical check). The orchestrator
bumps the file to the values the gate's note names,
`raise dcfs/coverage_baseline.txt to X / Y`, and cites that run in a commit
message of the branch, at the start of a line:
`Coverage-run: lines X branches Y (CI run ID or URL)`, with the values the
coverage gate printed for the run, rounded to two decimals, the same values
its note names (the check compares them exactly: cite the printed value, not
one truncated). `gated_files_tool` (`tools/agents/README.md`) makes the
check at merge, over the whole branch: it
refuses a value that is lower than before (whatever is cited), a raise with
no `Coverage-run` line of the range that has the new value, a baseline that
is not `lines X` and `branches Y` with two decimals each, and a malformed
`Coverage-run` line. The tool cannot tell a run that happened from one that
did not; a baseline above what CI measures fails the coverage gate of CI,
which is what catches a false citation.
