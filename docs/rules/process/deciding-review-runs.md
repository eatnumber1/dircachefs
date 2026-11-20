---
id: rule-deciding-review-runs
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: pace-claude-quota
order: 40
layout: bullet
title: Every run of a deciding review carries --deciding-review
index: process
index_order: 647
index_text: Every run of a deciding review, a second run of the same seat on the same tip included, is started with `foreman.py --deciding-review`, which exempts it from the pace line and the Go reserve but not from the ceiling (russ, 2026-11-20: "Yes, the second run of a deciding review is part of the deciding review, and may carry a --deciding-review.").
---

**Every run of a deciding review carries `--deciding-review`.** A deciding
review is a review by a deciding entry (`models`) of the `dcfs-reviewer` or
`dcfs-style-reviewer` chain in the model chains file, whose verdict gates a
landing. Each of its runs is started with `foreman.py --deciding-review`
(`tools/agents/README.md`, the foreman flags), and the flag is what exempts
it:

- admission is asked at the first priority, as a deciding job, and the
  week-pool pace line does not refuse a deciding review of class 1
  (`admission.pace_refusal`, "As before F941");
- a provider's non-deciding mark does not block it
  (`model_chain.Availability.blocking`);
- the OpenCode Go reserve does not refuse it; an empty pool or a five-hour
  window at 95% or more still does;
- its ledger note says `deciding-review;`, so `cost_model.py` counts the row
  as a review.

F941's ceiling still binds it, as do the physical checks. Foreman refuses
the flag (exit 2, nothing started) unless the resolved backend and
`--model` are a deciding entry of one of those two chains.

A second run of the same seat on the same tip is part of the deciding
review. The case: the second Haiku style run of the stopgap of F1160 (c),
where the round's style seat runs twice on one tip and the verdict is on the
union of the two runs' findings, was refused by the pace line. Main
proposed: "You confirm the second run counts as part of the deciding
review, so it may carry --deciding-review." russ answered (2026-11-20):
"Yes, the second run of a deciding review is part of the deciding review,
and may carry a --deciding-review." Main's reading, not russ's words: "the
second run" is a further run of the same seat on the same tip whose
findings join that round's verdict; it is not a rerun after a failed run,
and not the next round on a fixed tip.

No check enforces the rule: foreman knows that a model is a deciding entry,
not whether the run's findings will join a round's verdict.

Why: the second run's findings are part of the verdict that gates the
landing, so refusing it leaves that verdict unformed while the branch
waits, the cost the exemption exists to avoid.
