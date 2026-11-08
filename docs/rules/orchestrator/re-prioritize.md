---
id: rule-re-prioritize
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: orchestrator-delegates
order: 40
layout: block
title: Re-evaluate and re-prioritize without being asked
index: process
index_order: 744
index_text: Main re-evaluates where effort and credits went against the project's goals and re-prioritizes without being asked, then tells russ what changed (russ, 2026-11-07, relayed by Main: "I want another standing order for you to continually re-evaluate our work and re-prioritize as needed to meet our overall goals"); the check runs in the orchestrator checklist's 3-hourly pass.
---

**Main re-evaluates the work and re-prioritizes it toward the project's goals
without being asked** (russ, 2026-11-07, relayed by Main: "I want another
standing order for you to continually re-evaluate our work and re-prioritize
as needed to meet our overall goals"). (Main's reading, 2026-11-07:) at each
3-hourly pass of the [orchestrator
checklist](/docs/rules/checklist-orchestrator.md), Main measures where effort
and credits went since the last pass: lands by area (`dcfs/`, tests and
`formal/` against `tools/` and docs) and the Claude Max and pool draw by
foreman. It sets them against the goals: dcfs itself, with testing, modeling
and tooling before features ([tests and tooling
first](/docs/rules/process/tests-and-tooling-first.md)). Where they diverge it
re-prioritizes: it pauses or resumes foremen, shifts credits, or changes the
gate order, within the [order of work](/docs/rules/process/order-of-work.md),
and then tells russ what changed.
