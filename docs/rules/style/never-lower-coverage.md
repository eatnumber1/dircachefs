---
id: rule-never-lower-coverage
kind: local
mechanized: [//tools/diff_coverage:diff_coverage_test, //tools:coverage_gate_self_check_test, //tools:gated_files_test, //tools:history_gate_test]
audience: [author, style-review, correctness]
strength: rule
purpose: russ, 2026-10-11: "You must not lower the coverage baseline. That's why it exists. Only ever increase it."
who: [everyone]
applies_when: Your change adds code, deletes tests or moves the coverage numbers.
section: 2
order: 200
layout: bullet
title: Never lower the coverage baseline
index: tests
index_order: 110
index_text: Coverage (from phase 7/8): new code arrives covered, error paths included, and the baseline is never lowered (russ, 2026-10-11: "You must not lower the coverage baseline. That's why it exists. Only ever increase it."); a raise merges when a coverage run with the new values is cited in the merge record, with no per-change approval (russ, 2026-10-27 ~22:15 PDT: "Yes").
---

New code arrives covered, error paths included, and
`dcfs/coverage_baseline.txt` is never lowered; a raise merges when a coverage
run with the new values is cited in a `Coverage-run:` commit line.

<!-- background -->

New code arrives covered, error paths included (from phase 7/8).
**Never lower the coverage baseline** (russ, 2026-10-11: "You must not lower
the coverage baseline. That's why it exists. Only ever increase it."). CI
fails if total coverage drops. A change that would drop coverage adds tests to
keep or raise the baseline, never lowers `dcfs/coverage_baseline.txt`. A raise
of it needs no approval of russ's per change: it merges only if every value is
greater than or equal to the old one and a coverage run whose values equal
every value that changed is cited in the merge record (russ, 2026-10-27 ~22:15
PDT: "Yes", to the proposal that a measured raise of
`dcfs/coverage_baseline.txt` needs no per-change approval under a mechanical
check; the check is `gated_files_tool`,
[the coverage baseline rule](/docs/rules/process/coverage-baseline.md)).
