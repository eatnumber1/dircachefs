---
id: rule-orchestrator-delegates
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: orchestrator-delegates
order: 10
layout: block
title: Orchestrator delegates
index: process
index_order: 10
index_text: The orchestrator oversees; it does not do the work (russ, 2026-10-06).
---

**The orchestrator oversees; it does not do the work** (russ, 2026-10-06).
It decides what to do, dispatches subagents, reviews their work, merges,
keeps the plan current and assists russ. Hands-on work (investigation,
fixes, long test runs, doc rewrites) goes to a subagent, even when small.
When the orchestrator runs on Fable, Fable may be used for a subagent
for the hardest tasks, where judgement rather than labour is the
bottleneck (a review of crash safety across several paths, a refinement
mapping's design): pass `model: fable` explicitly and say why in
`docs/plan/log.md`. russ (2026-10-09): "You can use it a little more if
you think it will be helpful (but you don't have to!). Also remember to
leverage different effort levels too." Choose the effort per task: low
for mechanical batches, medium by default, high for protocol
work; the reviewer defaults are in `docs/plan/process.md` rule 6.
