---
id: rule-default-to-the-repo
kind: local
mechanized: none
audience: [author, orchestrator]
strength: rule
section: no-trust-gate-bypass
order: 40
layout: bullet
title: Default to the repository
index: process
index_order: 422
index_text: Everything goes in the repository except what russ enumerated: keys and credentials, screen answer keys, the Gemini quota source, and handoffs (russ, 2026-11-07: "I've enumerated what I don't want in the repo, and everything else should be.").
---

**Everything goes in the repository except what russ enumerated** (russ,
2026-11-07: "I've enumerated what I don't want in the repo, and everything
else should be."). (Main's list, 2026-11-07:) out of the repository are keys
and credentials and the screen answer keys ([keys stay on this
machine](/docs/rules/process/keys-stay-on-this-machine.md)), the Gemini quota
source, and the handoffs of Main and of the foremen. Anything else is in the
repository without asking russ, so a question whether something may go in is
settled by this list.

Handoffs stay out (russ, 2026-11-04: "Foreman handoffs should stay private.",
`docs/plan/notes/cold-boot-state-2026-11-04.md` section 2; the rest of russ's
answer, relayed by Main on 2026-11-07: "The initial prompts however need
periodic refinement in case a foreman is shut down and needs to be restarted
from nothing"). (Main's reading, 2026-11-07:) the repository will be public,
and a handoff carries machine names, routing, costs and the day-to-day
running, is not reviewed and can hold the Gemini quota source. Durable truth
goes in the repository (briefs, rules, follow-up rows, notes); a handoff is
session state, a local cache that nobody reviews, and a brief must restart
its foreman from nothing.
