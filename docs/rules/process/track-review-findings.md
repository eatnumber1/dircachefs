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
index_text: Track review findings; a review ends with a findings block in the form every-finding-blocks gives (russ, 2026-10-17/18).
---

**Track review findings so trends show** (russ, 2026-10-17 and 2026-10-18:
"I'd like to start collecting data on issues found during code review, so we
can look for trends." and "Remember to track reviewer findings so we can look
for patterns."). (Orchestrator's reading of the mechanism:) when any review
reports (Claude reviewer, style reviewer, Gemini, Argon, a foreman Flash
review), record its findings and remarks with
`tools/agents/review_findings.py add --step S --round R --reviewer X --date D`
into that review's own file,
`docs/plan/review-findings/<step>/<role>-<round>.tsv` (one file per review;
russ, 2026-11-11: "After this lands, do the same with review-findings.tsv,
and any other single-file ledgers we have."; 2026-11-13: "Maybe one file per
reviewer per review? One file per finding will generate a TON of files"),
on the step's own branch, run from its lane (the tool refuses the main
checkout, which no tool writes into; russ, 2026-10-30: every foreman merges
its own work with `merge_lane`, which needs a clean main checkout); a
review with neither findings nor remarks gets a `none` row. `add` records a
review once: the next round is the next file. At merge, fill each
finding's outcome on that branch, in the review's file (fixed with a commit,
declined, or question). `review_findings.py summary`
reports patterns, which drive which style rules to mechanize (25.39).

**A review ends with a findings block**, one finding or remark per line in
the form
[every finding blocks](/docs/rules/process/every-finding-blocks.md) gives, or
the single line `none`. The ledger's row adds, fields separated by " | ":
category (correctness, test-gap, model-gap, dead-code, comment-accuracy,
contract-claim, status-handling, naming, test-shape, commit-hygiene, docs,
style-other), mechanizable (checked|could|no) and outcome, filled when the
finding is recorded.

(Church's reading, under [every finding
blocks](/docs/rules/process/every-finding-blocks.md):) the severity column
holds `blocker` for a finding and `remark` for a remark, the only values
`review_findings.py add` accepts besides `none`; the recorder maps a
finding to `blocker`, and no reviewer writes it. Rows recorded before that
rule hold the grades `should` and `nit`, which `add` refuses for a new row
(`review_findings.OLD_GRADES`).

(Knuth's reading, 2026-11-16, F903, of every finding blocks' remark,
which "never names a broken rule and needs no fix":) a remark's row leaves
the rule field, which holds the rule a finding breaks, empty and is
recorded with the outcome noted, which no finding's row takes;
`review_findings.py add` refuses a remark row that names a rule or has
another outcome, and a finding's row recorded as noted.
