---
id: rule-pause-after-three-runs
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: pause-after-three-runs
order: 10
layout: bullet
title: Pause after three runs
index: process
index_order: 440
index_with: parallelism-and-budget
---

If a step needs more than about three agent runs to land, pause and tell
russ: something is probably wrong with the step.
