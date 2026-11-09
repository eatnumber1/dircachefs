---
id: rule-one-quality-bar
kind: local
mechanized: none
audience: [author, orchestrator, rules, correctness]
strength: rule
section: docs-are-code
order: 20
layout: block
title: One quality bar for all code
index: process
index_order: 99
index_text: One quality bar for every change, whatever its path, docs included: the same maximum escape rate, and a lighter reviewer setup for a job only where measured to meet it (russ, 2026-11-07: "Why are you holding dcfs/ and formal/ to a different review bar than the rest of our code? I want a high quality bar everywhere.").
---

**One quality bar for all code: every change is held to the same bar,
whatever its path, docs included** (russ, 2026-11-07, relayed by Main: "Why
are you holding dcfs/ and formal/ to a different review bar than the rest of
our code? I want a high quality bar everywhere."; Main's instruction,
2026-11-07: "one quality bar for all code, docs included"). Docs are held to
it because [docs are code](/docs/rules/process/docs-are-code.md).

(Main's reading, 2026-11-07, which reconciles this ruling with [bar is the
job](/docs/rules/process/bar-is-the-job.md):) "the bar is an outcome, the
same maximum escape rate for every change, whatever the path. The reviewer
setup (models, passes, effort) is the means, and may differ by job only where
Knuth's slice_score has measured that a lighter setup meets the same bar.
Where nothing is measured, the strongest setup applies." Slice scoring is
`tools/agents/slice_score.py`. A rule or tool that sets a lighter setup by
path without that measurement conflicts with this one; row F741 in
`docs/plan/followups.tsv` lists them until each is changed.

The dcfs-reviewer round on every step is checked by
[one review bar](/docs/rules/process/one-review-bar.md) (`review_verdict`,
row F744).
