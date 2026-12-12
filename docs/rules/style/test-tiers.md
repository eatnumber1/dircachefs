---
id: rule-test-tiers
kind: local
mechanized: none
audience: [author, style-review, correctness]
strength: rule
section: 2
order: 150
layout: bullet
title: Test tiers
slice: [tests]
index: tests
index_order: 130
index_text: Test sizes are tiers: every test declares `size` and `timeout`; `small` runs constantly, `medium` before submitting, `large` and `enormous` in CI.
---

**Tiers**: Bazel `size`. `small` (about a minute in all,
`--config=fast`), `medium` (`--config=presubmit`), `large`/`enormous`
(CI). Every test declares `size` and `timeout`; a guest test declares
`size` only (the QEMU macros refuse a missing size, and a timeout: every
guest test has the one limit, `eternal`); pick the tier from the measured
duration. The soak test is `manual`.
