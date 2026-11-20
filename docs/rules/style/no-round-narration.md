---
id: rule-no-round-narration
kind: local
mechanized: none
audience: [author, style-review, fact-check]
strength: rule
section: 7
order: 70
layout: bullet
title: No review-round narration
index: style
index_order: 695
index_text: Plan notes and commit bodies do not narrate review rounds; the rounds' history lives in the review records (russ, 2026-11-20: "Neither").
---

**Plan notes and commit bodies do not narrate review rounds.** Asked on
2026-11-20 "May plan notes and commit bodies narrate review rounds?",
russ answered: "Neither". In Main's statement of the ruling (row F1161): a
commit body says what the change is and why, with its evidence; a note
states what is true and what was measured. The history of the review
rounds ("round 3 found X, round 4 fixed Y") lives in the review records,
the findings files under `docs/plan/review-findings/` and the recorded
verdicts (`tools/agents/README.md`, "review_verdict"), not in the text.

What may stay is a fact that a measurement was retaken, with the commit it
was retaken at, since that is evidence about the measurement. So a change
a review asked for is described like any other change, by what it changes
and why ("the bound's condition is per arm"), not by the round that asked
for it.
