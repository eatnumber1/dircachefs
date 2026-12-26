---
id: rule-nonreproducible-failure-ratchet
kind: local
mechanized: none
audience: [orchestrator, author]
strength: rule
section: nonreproducible-failure-ratchet
order: 10
layout: block
title: Non-reproducible failures ratchet
index: process
index_order: 97
index_text: A non-reproducible failure is cleared as green only after changes that make it more debuggable or observable (russ, 2026-10-30).
---

When a failure is irreproducible, an agent must improve the debug output before
the pass.

<!-- background -->

russ, 2026-10-30: "A non-reproducible failure, after investigation and
material attempts to reproduce it, can be cleared as green only after
meaningful changes have been made to make the issue more debuggable or
observable next time. That way a non-reproducible change can ratchet
towards a solution every time it occurs."

A failure that will not reproduce is not cleared by a rerun. Before it is
marked green, the investigation and the attempts to reproduce it are done,
and the change that makes the next occurrence explain itself is merged: a
log line, a counter, a dump or an assertion at the place where the failure
was hidden. The first application is F317, cleared in log 6ac98052 once
its observability merged.
