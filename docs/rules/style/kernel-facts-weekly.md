---
id: rule-kernel-facts-weekly
kind: local
mechanized: none
audience: [author, style-review, correctness]
strength: rule
section: 2
order: 170
layout: bullet
title: Kernel-facts pins run weekly
index: tests
index_order: 160
index_text: The kernel-facts pins test the kernel, not dcfs, so they run only weekly (russ, 2026-10-18).
---

**The kernel-facts pins test the kernel, not dcfs** (russ, 2026-10-18,
steps 17.6 and 17.6b). `kernel_facts_test` runs only in the weekly
workflow, never in the fast, presubmit or per-push tiers.
