---
id: rule-two-failures-stop
kind: local
mechanized: none
audience: [author, orchestrator]
strength: rule
section: two-failures-stop
order: 10
layout: bullet
title: Two failures stop
index: process
index_order: 130
index_text: Rules for every agent: stop after two failures, report only what you observed, stay in your lane.
---

When an error defeats an agent twice, the agent must stop the work. When an
error defeats an agent twice, the agent must report the error.

<!-- background -->

If the same build or test error defeats you twice, stop and report.
