---
id: rule-roles
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: roles
order: 10
layout: bullet
title: Roles
index: process
index_order: 20
index_with: orchestrator-delegates
---

**Orchestrator**: the strongest available model, in a long-running
session with russ. It does not write step code. It prepares each step,
dispatches it to a subagent, reviews every diff, runs the tests, merges,
keeps `README.md`'s status table and `log.md` current, and talks to
russ.
