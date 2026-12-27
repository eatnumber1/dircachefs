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
index: tests
index_order: 130
index_text: Test sizes are tiers: every test declares `size` and `timeout`; `small` runs constantly, `medium` before submitting, `large` and `enormous` in CI.
---

A test must have an explicit size. A host test must have an explicit timeout.
A guest test must not have an explicit timeout. An author must choose the
size of a test by the measured duration.

<!-- background -->

**Tiers**: Bazel `size`. `small` (about a minute in all,
`--config=fast`), `medium` (`--test_size_filters=small,medium` runs
both), `large`/`enormous` (CI). Every test declares `size` and `timeout`; a
guest test declares `size` only (the QEMU macros refuse a missing size, and a
timeout: its class is its row of test/qemu/guest_limits.bzl, russ 2026-12-19: "Limit class,
sizes kept"); pick the tier from the measured
duration. The soak test is `manual`.
