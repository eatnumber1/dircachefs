---
id: rule-clerk-batches
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: clerk-batches
order: 10
layout: bullet
title: Clerk batches
index: process
index_order: 490
index_with: orchestrator-context
---

**Queue small plan and doc edits; send one clerk batch at a natural pause**
("Are you remembering to use the clerk to keep your token use low?",
2026-10-17). (Orchestrator's reading:) only an edit that unblocks a running
agent goes out at once. `dashboard_lanes.py clerk-queue add "<file>:
<change>"` queues an item; the Stop hook asks for a batch when no subagent
runs or at five items; `clerk-queue drain` prints the brief for one
dcfs-mechanical dispatch.
