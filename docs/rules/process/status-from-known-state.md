---
id: rule-status-from-known-state
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: status-from-known-state
order: 10
layout: bullet
title: Status from known state
index: process
index_order: 510
index_with: orchestrator-context
---

**A status update is answered from known state**. (Orchestrator's reading:) no
new tool calls unless something changed (a background `gh run watch` already
reports CI), and when the orchestrator's context is very large it proposes a
handoff and compaction at the next natural pause (russ, 2026-10-18: "Are you
still using subagents for work, to save on your expensive context
transfers?").
