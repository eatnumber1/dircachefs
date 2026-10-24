---
id: rule-never-lower-coverage
kind: local
mechanized: none
audience: [author, style-review, correctness]
strength: rule
section: 2
order: 200
layout: bullet
title: Never lower the coverage baseline
---

New code arrives covered, error paths included (from phase 7/8).
**Never lower the coverage baseline** (russ, 2026-10-11: "You must not lower
the coverage baseline. That's why it exists. Only ever increase it."). CI
fails if total coverage drops. A change that would drop coverage adds tests to
keep or raise the baseline, never lowers `dcfs/coverage_baseline.txt`.
