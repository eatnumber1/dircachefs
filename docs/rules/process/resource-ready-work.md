---
id: rule-resource-ready-work
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: parallelism-and-budget
order: 20
layout: block
title: Ready work for freed resources
index: process
index_order: 435
index_with: parallelism-and-budget
---

When a run ends, assign the freed resource its next ready work, or report
the idle resource and its next ready item. Finished or frozen work keeps
its branch and releases its lane. Check for idle free resources with ready
work before ending a turn (russ, 2026-10-24: "Yubaba being idle when there's
work to do is also something we should retrospect on").

F154 in `docs/plan/followups.tsv` records the reason: Yubaba sat idle after
its survey stopped, free models had no chain, and finished or frozen work
held lanes. It queues the ready queue and dashboard enforcement; this
checklist does not claim those mechanisms have landed.
