---
id: rule-orchestrator-context
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: orchestrator-context
order: 10
layout: block
title: The orchestrator's context is the expensive one
index: process
index_order: 480
index_text: The orchestrator's context is the expensive one (russ, 2026-10-17): clerk batches, one Explore agent for multi-lookups, status from known state, chores to subagents.
---

Every orchestrator tool call re-sends its whole conversation. So: the
orchestrator keeps judgement (reviewing diffs, deciding, talking to russ)
and hands mechanical bookkeeping (merge records in log.md and the phase
files, ledger rows, the census, plan text edits) to a dcfs-mechanical
clerk (Haiku, effort low) in one batched dispatch with exact instructions
(russ: "Agreed. But make it so you won't forget to do that." Also a memory
note). A self-handoff note lets russ compress the orchestrator's context
without losing the working state. It is session state, a local cache that
nobody reviews, and stays out of the repository; durable truth goes in the
repository as briefs, rules, follow-up rows and notes
([default to the repository](/docs/rules/process/default-to-the-repo.md)).

How that works in practice (russ, 2026-10-17 and 2026-10-18; each was a
slip he caught):
