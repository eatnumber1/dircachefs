---
id: rule-second-reviewer
kind: local
mechanized: none
audience: [orchestrator, correctness]
strength: rule
section: second-reviewer
order: 10
layout: block
title: A second reviewer of another family
index: process
index_order: 721
index_text: The other-family second dcfs-reviewer is provisionally suspended as a merge gate until Knuth rules on its usefulness under row F1180 (russ, 2026-11-22: "Yes, extend F1180 and provisionally suspend the same-family requirement until Knuth can figure out if it's useful"; that this suspends the second review as a gate is Main's reading); a step merges on its deciding verdicts, and a second may still run as Knuth's measurement, gating nothing. When the gate stands, every step gets a second dcfs-reviewer of a family other than the author's and the first reviewer's, findings triaged before the merge; the pairs feed slice scoring, which alone may drop or lighten it (Main, 2026-11-07: "The other-family second reviewer applies to every step.").
---

**Provisionally suspended as a merge gate** (russ, 2026-11-22, relayed
in Main 867: "Yes, extend F1180 and provisionally suspend the
same-family requirement until Knuth can figure out if it's useful").
That this suspends the other-family second review as a gate is Main's
reading, not russ's words. Until Knuth rules on the second
review's usefulness under row F1180 (Knuth's; his row F980 on keeping
this rule folds into it), a step merges on its deciding verdicts
([the deciding reviewer](/docs/rules/orchestrator/deciding-reviewer.md))
and waits for no second review. A second review may still run, as
Knuth's measurement for F1180: it gates nothing, and it is recorded as
below so that its findings reach his data. When Knuth rules, this
paragraph is rewritten to his ruling in the change that records it.
What follows is the rule as it stands when the gate applies.

A reviewer from a different model family tends to catch different
mistakes than the family that wrote the code. On every step, add a second
`dcfs-reviewer` dispatch on a model from a family other than the author's and
the first reviewer's, after the first review and without showing it the
first findings (Main, 2026-11-07: "The other-family second reviewer applies
to every step."; [one quality bar](/docs/rules/process/one-quality-bar.md)).
Record both in `docs/plan/review-findings/`, one file each (the second
with `review_findings.py add --suffix SUFFIX`, a name such as the model and
effort, as the same role in the same round); the reviewer column names the
model. The step merges on the
deciding review's verdict once the second review's findings are triaged; a
finding triaged as a fix gets a fix round like any other review's. The
pairs are input to slice scoring
(`tools/agents/slice_score.py`): the second reviewer is dropped or lightened
for a kind of job only where that scoring has measured that the lighter
setup meets the same bar.
