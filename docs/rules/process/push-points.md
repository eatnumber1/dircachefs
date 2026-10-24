---
id: rule-push-points
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: push-points
order: 10
layout: bullet
title: Push points
index: process
index_order: 450
index_with: parallelism-and-budget
---

Push points (russ, 2026-10-08): while development is fast, a push point
needs every merged branch green on its tiers and nothing more; CI catches
the sanitizer-only, coverage and large-tier failures. After launch, when
development slows, russ wants green pushes: a push point becomes a sync
point, and the candidate commit gets CI's checks locally first (plain
full suite, asan, ubsan, the coverage gate, the mutation tool's changed
mode) via one script that calls the same `.github/ci/*.sh` scripts.
