---
id: rule-check-before-claiming
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: check-before-claiming
order: 20
layout: block
title: Check before claiming
index: process
index_order: 741
index_text: A claim about the code cites a file and symbol read that turn (a report or finding, file:line); before proposing or withdrawing a step, search for the evidence against it; no plan change on an unchecked claim (russ, 2026-10-23).
---

Before an agent states a claim, the agent must read the source of the claim. An
agent must mark each unchecked claim. A note must not be the source of a claim.
Before an agent proposes a change, the agent must search for the evidence
against the change. An answer to russ must not list the checks of the agent.

<!-- background -->

A claim about what the code, the tests or the plan do cites a file and symbol
read in that turn (a finding or report that describes one commit cites
file:line; see [cite by symbol](/docs/rules/style/cite-by-symbol.md)); one not
read is said to be unchecked. Notes, handoffs and audits are leads, not
sources: they go stale. Before proposing or
withdrawing a step, a test or a rule, search the code, the tests and the
plan for the evidence against it (the existing test, the step that already
did it) and cite what was found or that nothing was. A plan change waits
until the claim behind it is checked. The checking is silent: answers to russ
use what was read without reporting it (russ, 2026-10-23: "You don't
have to tell me what you checked. Just do it silently and use that
knowledge to guide your answers to me."); citations go in the plan entry
or the commit, not the chat. Why (2026-10-23, after russ asked
whether a failed credential restore should poison the cache's database):
step 25.104 was queued without searching the tests, which already covered
the case through `setgroups` (25.9b), then withdrawn on an audit note's
claim that `setfsuid` reports no failure, which 25.15 had made untrue; it
was reinstated a turn later. russ: "Why do you keep messing up here?"
