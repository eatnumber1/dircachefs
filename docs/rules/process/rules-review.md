---
id: rule-rules-review
kind: local
mechanized: none
audience: [orchestrator, rules]
strength: rule
section: rules-review
order: 10
layout: block
title: Rules review
index: process
index_order: 805
index_text: A rule change goes to a rules reviewer before it lands, who judges whether it is overly restrictive and whether it can be made more mechanizable, and proposes the adjusted text (russ, 2026-11-05 and 2026-11-06).
---

**A rule change goes to a rules reviewer before it lands** (russ, 2026-11-05,
on rules overfitted from one remark: "Maybe instead you first send rule
changes to a reviewer who is tasked with judging if rules are overly
restrictive and also if the rule can be adjusted to be more mechanizable.").
It is a rule (russ, 2026-11-06, asked whether it was a rule or guidance: "It's
a rule."; 2026-11-05, on the proposal: "That sounds good."). A rule change is
a new rule file, or an edit to a rule file or to `docs/philosophy.md` that
changes what is required or permitted (its meaning, its scope or its
`strength:`); an edit that changes no obligation (a typo, a link, a path, a
step number) is not one. The review is of the text that will land. The
reviewer reads the [rules review index](/docs/rules/reviewer-rules.md) and
runs the [rules-reviewer checklist](/docs/rules/checklist-rules-reviewer.md).
A check that a landing rule change has had its review is row F518 of
`docs/plan/followups.tsv`. The reviewer proposes the adjusted text for each
finding; the brief gives it russ's verbatim words and the context that
prompted them, not a paraphrase alone; and it is a model of another family
than the author's, once one passes the model-quality effort's screens
([efforts](/docs/plan/efforts/README.md)), Opus until then (Main relaying
russ, 2026-11-05).

How to apply (Main's reading, 2026-11-05, not russ's words):

- Overly restrictive means: an absolute ("never", "always", "every", "must")
  that neither russ's words nor a principle they cite supports; a
  `strength: rule` where he suggested rather than decided; a scope wider than
  the evidence, such as a rule generalized from one instance to more than its
  kind of case; enforcement or process heavier than the need; a trigger on
  elapsed time where an event could trigger it instead
  ([no timers](/docs/rules/style/no-timers.md); agents' own timers stay
  allowed, [agent timers](/docs/rules/process/agent-timers.md)).
- Mechanizable means: a rewording would let a cheap check enforce the rule,
  and the reviewer names that check.
- Its findings are docs, and their fixes are re-reviewed as
  [reviewed slices](/docs/rules/process/reviewed-slices.md) says.
