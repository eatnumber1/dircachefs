---
id: rule-foreground-commands
kind: local
mechanized: none
audience: [author, orchestrator]
strength: rule
section: foreground-commands
order: 10
layout: bullet
title: Foreground commands
index: process
index_order: 180
index_with: two-failures-stop
---

An agent working a step waits for a command in the foreground (600000 ms
timeout; rerun if it needs longer) and never backgrounds it. The
orchestrator's exceptions are the background `bazel fetch` of a lane's
first command (see above) and agy jobs (`run_in_background`, see "Using
Gemini through `agy`"). Land is an exception for whoever runs it: it starts
detached ([land runs detached](/docs/rules/process/land-runs-detached.md)).
