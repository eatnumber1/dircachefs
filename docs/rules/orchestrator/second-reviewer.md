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
index_text: The other-family second dcfs-reviewer is provisionally suspended as a merge gate until Knuth rules on its usefulness under row F1180 (russ, 2026-11-22, answering Main's question whether the other-family second review should stay required while Knuth measures: "Yes, extend F1180 and provisionally suspend the same-family requirement until Knuth can figure out if it's useful"; that this suspends the second review as a gate is Main's reading of that question); a step merges on its deciding verdicts, and a second may still run as Knuth's measurement, which the step does not wait for and whose findings are each answered. When the gate stands, every step gets a second dcfs-reviewer of a family other than the author's and the first reviewer's, findings triaged before the merge; the pairs feed slice scoring, which alone may drop or lighten it (Main, 2026-11-07: "The other-family second reviewer applies to every step.").
---

**Provisionally suspended as a merge gate.** Main asked russ on
2026-11-22: "Whether to suspend the requirement meanwhile is a
quality-bar question, so it's yours. Should the other-family second
review stay required while Knuth measures, or be provisionally suspended
like the deciding reviewer's family rule?" russ answered: "Yes, extend
F1180 and provisionally suspend the same-family requirement until Knuth
can figure out if it's useful." That the answer suspends the
other-family second review as a gate is Main's reading of that
question, not russ's words. Until Knuth rules on the second review's
usefulness under row F1180 (Knuth's row F980 on keeping this rule folds
into it), a step merges on its deciding verdicts
([the deciding reviewer](/docs/rules/orchestrator/deciding-reviewer.md)).
A second review may still run, as Knuth's measurement for F1180. The
step does not wait for it. Each finding it makes is answered like any
other: by a fix round if the step has not landed, otherwise by a
followups row. It is recorded as below so that its findings reach the
F1180 data. It is on no change's path to landing, so it is paced like
ordinary work: no exemption of a deciding review
([deciding review runs](/docs/rules/process/deciding-review-runs.md))
applies to it, the week pools' exemption for a second in
[pace week pools](/docs/rules/process/pace-week-pools-until-planning.md)
included, so it runs through foreman, not as a `dcfs-reviewer` subagent
of the Agent tool, which `tools/agents/agent_guard.py` admits as deciding
by its type, and it meets the pace lines ordinary work meets (Main's
ruling, 2026-11-22, not russ's words). Row F745's check, which would make
the second review a gate, is held meanwhile. When Knuth rules, this
paragraph is rewritten to Knuth's ruling in the change that records it.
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
