---
id: rule-review-is-bottleneck
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: review-is-bottleneck
order: 10
layout: bullet
title: Review is bottleneck
index: tests
index_order: 240
index_text: Review is the bottleneck, so tests are placed in CI waves by what they catch before review (russ, 2026-10-18).
---

**Review is the bottleneck, and tests are placed accordingly** (russ,
2026-10-18: "Code review is expensive in tokens, and that's our real
bottleneck"): (Orchestrator's decision under that rule, step 5.13:) a test
moves to a later CI wave only if it is not catching bugs before review. The CI
cache is large and not duplicated (russ, 2026-10-18: "I'd prefer a large CI
cache to no cache hits, as long as there's no duplication."; step 5.6).
