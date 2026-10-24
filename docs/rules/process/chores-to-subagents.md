---
id: rule-chores-to-subagents
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: chores-to-subagents
order: 10
layout: bullet
title: Chores to subagents
index: process
index_order: 520
index_with: orchestrator-context
---

**Any chore of more than one tool call goes to a Haiku subagent** (russ,
2026-10-18: "Use subagents!"). (Orchestrator's reading:
one cheap command, such as a single quota read before a dispatch, stays
inline, since delegating it costs a dispatch turn plus the clerk's tokens;
better still is no orchestrator turn at all, a quota check in a PreToolUse
hook on agent dispatch or as the dispatched agent's first step.)
