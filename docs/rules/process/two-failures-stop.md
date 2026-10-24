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
index_text: Rules for every agent: stop after two failures, report only what you observed, stay in your lane, report design decisions with their alternative, leave the lane's Bazel server running, run commands in the foreground.
---

If the same build or test error defeats you twice, stop and report.
