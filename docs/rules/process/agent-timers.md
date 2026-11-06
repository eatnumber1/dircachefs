---
id: rule-agent-timers
kind: local
mechanized: none
audience: [author, orchestrator, rules]
strength: rule
section: agent-timers
order: 10
layout: block
title: Timers
index: process
index_order: 390
index_text: Agents may set timers for themselves (russ, 2026-10-17: "The timer ban only applies inside our codebase. Not to agents themselves.").
---

Timers in the codebase stay banned (style 1.11; the dashboard tool's hourly
meter reading is the one approved exception). Agents themselves may set
timers: a self-scheduled wakeup at a quota reset or a check-back on a long
job is fine (russ, 2026-10-17: "The timer ban only applies inside our
codebase. Not to agents themselves.").
