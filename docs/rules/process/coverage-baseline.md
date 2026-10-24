---
id: rule-coverage-baseline
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: coverage-baseline
order: 10
layout: bullet
title: Coverage baseline
index: tests
index_order: 120
index_with: never-lower-coverage
---

Coverage baseline (russ, 2026-10-08, 2026-10-11): the gate fails on drops
only; a rise prints the suggested bump. The orchestrator bumps
`dcfs/coverage_baseline.txt` to a higher value when coverage rises. **Never
lower the coverage baseline** (russ, 2026-10-11: "You must not lower the
coverage baseline. That's why it exists. Only ever increase it."). If a change
would drop coverage, write tests to keep or raise the floor; never lower
`dcfs/coverage_baseline.txt`.
