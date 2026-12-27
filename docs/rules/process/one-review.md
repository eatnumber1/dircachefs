---
id: rule-one-review
kind: local
mechanized: none
audience: [author, orchestrator, correctness]
strength: rule
purpose: One reader finds the defects; more rounds cost more than they find (russ, 2026-12-10).
who: [everyone]
applies_when: A change is ready for review, or you review one.
section: one-review
order: 10
layout: block
title: One review
index: process
index_order: 105
index_text: A change to code gets one review, of behaviour and tests; docs, the plan and follow-up rows need none (russ, 2026-12-10).
---

- A reviewer must read each code change once.
- A reviewer must report each defect of behaviour or a test.
- A reviewer must not report a defect of wording.
- A reviewer must check whether each behaviour change has a failing test.
- When an author fixes a finding, the reviewer must read the fix alone.
- An author may submit a document or a follow-up row without a review.

<!-- background -->

From the process reset of 2026-12-10, whose text stood in `AGENTS.md`: "A change
to code gets one review: one reader reads the diff once and reports defects in
behaviour or in tests, nothing else; the reader also checks that each behaviour
change has a test that fails without it. A fix is read by itself. Commit
messages, rows and wording are not reviewed." and "Docs, the plan and follow-up
rows need no review." The exception is a commit's `Weakens` and `Grows`
lines: the reviewer judges each ([test
weakening](/docs/rules/process/test-weakening.md)). That the reader judges
test-first, and not the presubmit, is russ's ruling of 2026-12-14 ([test
first](/docs/rules/style/test-first.md)).
