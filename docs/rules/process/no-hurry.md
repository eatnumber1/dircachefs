---
id: rule-no-hurry
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: no-hurry
order: 10
layout: bullet
title: No hurry
index: process
index_order: 418
index_text: There is no deadline: speed is not a reason to skip a check, and before an action that changes state (a dispatch, a kill, a merge, a lane's use) look first (russ, 2026-10-24).
---

An agent must not skip a check for speed. Before an agent changes a state,
the agent must check the state.

<!-- background -->

**There is no deadline; speed is not a reason to skip a check** (russ,
2026-10-24: "stepping back, take a deep breath, and move carefully. It feels
like you're rushing and making mistakes. There's no hurry. We've got no
deadline."). That evening's mistakes all came from speed: a merge that was
submitted only a step's tests, two lane collisions, three jobs at once on a
rate-limited endpoint, a pattern kill that took out a fix. Before an action
that changes state (a dispatch, a kill, a merge, a lane's use), look first:
who is in the lane, what a pattern matches, what is committed. A red main or
a waiting queue is not a reason to improvise around a result that has not
arrived.
