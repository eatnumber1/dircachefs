---
id: rule-track-review-findings
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: track-review-findings
order: 10
layout: bullet
title: Track review findings
index: process
index_order: 550
index_text: Track review findings; a review ends with a findings block (russ, 2026-10-17/18).
---

**Track review findings so trends show** (russ, 2026-10-17 and 2026-10-18:
"I'd like to start collecting data on issues found during code review, so we
can look for trends." and "Remember to track reviewer findings so we can look
for patterns."). (Orchestrator's reading of the mechanism:) when any review
reports (Claude reviewer, style reviewer, Gemini, Argon, a foreman Flash
review), record its findings with
`tools/agents/review_findings.py add --step S --round R --reviewer X --date D`
in `docs/plan/review-findings.tsv` on the step's own branch, run from its
lane (the tool refuses the main checkout, which no tool writes into; russ,
2026-10-30: every foreman merges its own work with `merge_lane`, which needs a
clean main checkout); a review with no findings gets a `none` row. At merge,
fill each finding's outcome on that branch (fixed with a commit, declined, or
question). `review_findings.py summary` reports patterns, which drive which
style rules to mechanize (25.39).

**A review ends with a findings block**, one finding per line, fields
separated by " | ": severity (blocker|should|nit) | category (correctness,
test-gap, model-gap, dead-code, comment-accuracy, contract-claim,
status-handling, naming, test-shape, commit-hygiene, docs, style-other) |
rule (a style.md section or AGENTS.md rule, or empty) | file:line | one-line
summary | mechanizable (checked|could|no) | open. A review with no
findings ends with the single line `none`.
