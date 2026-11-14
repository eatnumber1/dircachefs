---
id: rule-routing-duty
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: model-choice
order: 50
layout: bullet
title: Route, do not report
index: process
index_order: 699
index_text: In every scheduled check the routing foreman resolves each idle or quiet foreman that has fit queued work (routes it by model_chain from what is available now, admits it, tells it through its inbox) and fills a perishable pool that would expire unspent while fit work waits; liveness lines say what it did; Main hears only exceptions, among them no fitting route and a priority conflict (escalate-to-main) (russ, 2026-11-05: "Isn't Lamport supposed to be doing that?").
---

**The routing foreman routes; it does not report what waits** (russ,
2026-11-05, after routing questions kept reaching him and Main: "You're doing
a lot of fixing of routing when I ask. Isn't Lamport supposed to be doing
that?"). The routing foreman is the observability effort's
(`docs/plan/efforts/observability/AGENTS.md`). Here *idle* and *quiet* mean
the same thing: a foreman that is not *moving* and has gone over an hour
without a change, as items 4 and 5 of
[spend perishable quota](/docs/rules/process/spend-perishable-quota.md)
define them; *fit queued work* is queued work (open rows or inbox items) that
some available route fits. In every scheduled check:

- **An idle or quiet foreman with fit queued work is resolved in that
  check.** Pick its route with `tools/agents/model_chain.py` from what is
  available now, never "wait for pool X" while another fit route is free;
  admit it; tell the foreman through its inbox. Escalate to Main only when
  no route fits or a priority conflict needs deciding
  ([escalate to Main](/docs/rules/process/escalate-to-main.md)).
- **A perishable pool that would expire unspent while fit work waits is
  filled in the same
  check**
  ([spend perishable quota](/docs/rules/process/spend-perishable-quota.md)).
- **A liveness line reports what the routing foreman did** ("routed Milner
  F284 to Sol"), not what is waiting ("needs a non-Ollama route"). What
  stays listed is only what it could not resolve, named as a blocker or as
  an escalation to Main.
- **The digest to Main is at most one message per check, sent only when
  the check found an exception**: a restart, an item only russ can decide,
  a priority conflict or a failure with no owner (russ, 2026-11-06: "Yes.";
  [escalate to Main](/docs/rules/process/escalate-to-main.md)). A check
  with no exception sends Main nothing.

Not mechanized yet: Hopper's liveness flag (a foreman quiet for over an hour
with fit queued work and a free route; its row is the observability
effort's) is the check's input and covers the first clause's detection, not
the routing itself.
