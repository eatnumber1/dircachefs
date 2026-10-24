---
id: rule-explore-for-lookups
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: explore-for-lookups
order: 10
layout: bullet
title: Explore for lookups
index: process
index_order: 500
index_with: orchestrator-context
---

**A question that needs more than one lookup goes to one Explore agent
with all the sub-questions at once** ("Remember to use subagents to keep
tool calls from wasting lots of tokens copying context!", 2026-10-18),
(Orchestrator's reading:) even when each grep looks quick, the
orchestrator only composes the answer from its report; CI log digging and
any multi-command lookup go to one Haiku or Explore agent.
