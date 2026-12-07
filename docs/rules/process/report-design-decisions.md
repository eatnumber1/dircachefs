---
id: rule-report-design-decisions
kind: local
mechanized: none
audience: [author, orchestrator]
strength: rule
section: report-design-decisions
order: 10
layout: bullet
title: Report design decisions
index: process
index_order: 160
index_with: two-failures-stop
---

A design decision you make inside a step that has a real alternative (one
russ might choose differently) goes in your report for the step's As built
notes, with its alternative; if it changes user-visible behaviour or a
guarantee, it also gets a question row for russ before the merge ([every
question to russ has a row](/docs/rules/process/russ-questions-ledger.md)).
