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
index_text: Main re-evaluates where effort and credits went against the project's goals and re-prioritizes without being asked (russ, 2026-11-07, relayed by Main: "I want another standing order for you to continually re-evaluate our work and re-prioritize as needed to meet our overall goals"); the check runs in the orchestrator checklist's 3-hourly pass.
---

**Main re-evaluates the work and re-prioritizes it toward the project's goals
without being asked** (russ, 2026-11-07, relayed by Main: "I want another
standing order for you to continually re-evaluate our work and re-prioritize
as needed to meet our overall goals"). (Main's reading, 2026-11-07:) at each
3-hourly pass of the [orchestrator
checklist](/docs/rules/checklist-orchestrator.md), Main measures where effort
and credits went since the last pass: lands by area and the Claude Max and
pool draw by foreman. It sets them against the goals: dcfs itself, with
testing, modeling and tooling before features ([tests and tooling
first](/docs/rules/process/tests-and-tooling-first.md)). Where they diverge
it re-prioritizes: it pauses or resumes foremen, shifts credits within each
pool's line ([spend perishable
quota](/docs/rules/process/spend-perishable-quota.md)), or changes the gate
order, within the [order of work](/docs/rules/process/order-of-work.md);
(Main's decision, 2026-11-07:) a change to an order russ set himself (his
words in the row or the plan) goes to him as a proposal, and any other
reorder is Main's to make and then report. It reports what changed at russ's
next check-in, and sends a push notification only as [when to notify
russ](/docs/rules/process/push-notifications.md) says.

(A reading, not russ's or Main's words:) the areas are those the goals name:
features (`dcfs/` outside its tests), tests (the tests under `dcfs/` and the
test harness), models (`formal/`), tooling (`tools/` outside `tools/agents/`),
and agent and process machinery (`tools/agents/`, `docs/rules/`,
`docs/plan/`); Main's 2026-11-07 split of `dcfs/`, tests and `formal/` against
`tools/` and docs could not tell tooling from features. "Continually" also
means between passes: a message that a pool has drifted off its line, or that
a foreman is idle with work queued, starts the same re-evaluation. Row F736
builds the measurement, a report of lands by area and draw by foreman since a
time; `mechanized:` names it once it lands.
