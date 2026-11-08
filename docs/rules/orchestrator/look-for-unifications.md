---
id: rule-look-for-unifications
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: orchestrator-delegates
order: 30
layout: block
title: Look for unifications without being asked
index: process
index_order: 743
index_text: Main looks for mechanisms that are special cases of one model, without being asked, and hands each unification to the mechanisms' owner (russ, 2026-11-07: "I want a standing order to look for similar unifications / simplifications / reframings in the future. I don't want to have to ask you."); the check runs in the orchestrator checklist's 3-hourly pass.
---

**Main looks for unifications, simplifications and reframings without being
asked** (russ, 2026-11-07, relayed by Main: "I want a standing order to look
for similar unifications / simplifications / reframings in the future. I don't
want to have to ask you."). (Main's reading, 2026-11-07:) the question is
which of the mechanisms we have are special cases of one model, and whether
the owner of those mechanisms has the unification. Main's examples from that
day: free quotas as perishable pools that expire at once; a review as a cached
build action; ledgers as records plus generated views; stalls as a waits-for
graph. (Reading, not russ's or Main's words:) the owner has it when a
follow-up row in the owner's name states the model and the mechanisms it
replaces or explains. The check runs in the 3-hourly pass of the
[orchestrator checklist](/docs/rules/checklist-orchestrator.md), with
[find and fix problems](/docs/rules/orchestrator/find-and-fix-problems.md).
