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
---

**Tiers**: Bazel `size`. `small` (about a minute in all,
`--config=fast`), `medium` (`--config=presubmit`), `large`/`enormous`
(CI). Every test declares `size` and `timeout` (the QEMU macros refuse a
missing one); pick the tier from the measured duration. The soak test is
`manual`.
