---
id: rule-red-ci-until-ship
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: red-ci-until-ship
order: 10
layout: bullet
title: Red CI until ship
index: tests
index_order: 230
index_text: Until we ship a red CI is not a problem; large-tier failures are fixed forward (russ, 2026-10-17).
---

**Until we ship, a red CI is not a problem** (russ, 2026-10-17, declining
a pre-push run of the large tests a change reaches: "No. Until we ship, a
red CI is not a problem."). (Orchestrator's reading: the large and
enormous tiers run in CI and failures there are fixed forward; do not
propose pre-push or pre-merge gates for them, do not hedge a "push or not"
answer on untested large tests: say push, watch CI and dispatch fixes for
any failure. Revisit when dcfs ships.)
