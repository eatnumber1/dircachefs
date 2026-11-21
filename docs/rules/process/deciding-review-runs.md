---
id: rule-deciding-review-runs
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: pace-claude-quota
order: 40
layout: bullet
title: A foreman run of a deciding review may carry --deciding-review
index: process
index_order: 647
index_text: Any run of a deciding review that foreman launches, a second run of the same seat on the same tip included, may carry `foreman.py --deciding-review`, which spares it the Go reserve unless the pool is closed and, while pacing is on, the week-pool pace line as `pace-week-pools-until-planning.md` says, but not the ceiling or holds; a reviewer subagent is deciding by its type and takes no flag (russ, 2026-11-20: "Yes, the second run of a deciding review is part of the deciding review, and may carry a --deciding-review.").
---

**A foreman run of a deciding review may carry `--deciding-review`.** A
deciding review is a review whose verdict gates a landing, run by a
deciding entry (in a chain's `models` list, not `non_deciding`) of a
reviewer chain foreman accepts for the flag (`foreman.deciding_refusal`;
`tools/agents/README.md`, "OpenCode backend" and "API backend"; today
`dcfs-reviewer`, `dcfs-style-reviewer` and `dcfs-rules-reviewer`). Each
run of it that foreman launches may carry `foreman.py --deciding-review`.
A reviewer subagent of Claude Code's Agent tool (`dcfs-reviewer` or
`dcfs-style-reviewer`) does not go through foreman and takes no flag:
`tools/agents/agent_guard.py` makes it a deciding review by its
`subagent_type`. What the flag does (`foreman.run_foreman`'s
`deciding_review`, which reaches `foreman.admission_refusal`,
`foreman.go_reserve_refused` and `foreman.record_ledger_row`, and
`tools/agents/README.md`, "OpenCode backend" and "API backend", are its
reference; a change to the flag changes this list with it):

- admission is asked at the first priority, as a deciding job. While
  `pace_week_pools` is on, the week-pool pace line exempts it as
  [week-pool pacing](/docs/rules/process/pace-week-pools-until-planning.md)
  says (`admission.week_pace_exempt`). The API credit's pace line, which
  `pace_week_pools` does not switch, exempts it only for a coordinator of
  class 1 or of none (`admission.pace_exempt`);
- a provider's non-deciding mark does not block it
  (`model_chain.Availability.blocking`);
- the OpenCode Go reserve does not refuse it; a closed pool still does
  (used up, a five-hour window at 95% or more, no reading of the pool, or
  a reading of a window that has ended: `cost_reserve.reserve`, refused in
  `cost_reserve.gate`), and a reserve foreman cannot read does not refuse
  it;
- its ledger note says `deciding-review;`, so `cost_model.py` counts the row
  as a review.

The ceiling and the holds of [Claude
quota](/docs/rules/process/pace-claude-quota.md) (F941;
`admission._headroom_decision`, `admission_policy.scarcity_refusal`) still
bind it, as do the shared window reservations
(`admission.reserved_decision`), the physical checks and the OpenRouter and
DeepSeek money gates (`tools/agents/README.md`). Foreman refuses the flag
(exit 2, nothing started) unless the run is `--read-only` and the resolved
backend and `--model` are a deciding entry of one of those chains.

A second run of the same seat on the same tip is part of the deciding
review. The case (Main's question to russ, 2026-11-20): a stopgap in which
the round's style seat runs twice on one tip, with the verdict on the union
of the two runs' findings, had its second Haiku run refused by the pace
line. Main proposed: "You confirm the second run counts as part of the
deciding review, so it may carry --deciding-review." russ answered
(2026-11-20): "Yes, the second run of a deciding review is part of the
deciding review, and may carry a --deciding-review." Main's reading, not
russ's words: "the second run" is a further run of the same seat on the
same tip whose findings join that round's verdict; it is not a rerun after
a failed run, and not the next round on a fixed tip. Those are runs of a
deciding review as well and may carry the flag; the reading only says which
run russ's words name.

No check enforces the rule: foreman accepts the flag on any read-only run
of a deciding entry, a second on the same tip included; it cannot tell
whether a run belongs to a deciding review.

Why: each run's findings are part of the verdict that gates the landing, a
second run's as much as the first's. Refused by the pace line, the Go
reserve or a provider's non-deciding mark, the round has no verdict until
the run is admitted, and the branch cannot land meanwhile: the delay to
landings the exemption exists to avoid.
