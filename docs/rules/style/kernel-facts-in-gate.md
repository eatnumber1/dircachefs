---
id: rule-kernel-facts-in-gate
kind: local
mechanized: none
audience: [author, style-review, correctness]
strength: rule
section: 2
order: 170
layout: bullet
title: Kernel-facts pins run in the gate
index: tests
index_order: 160
index_text: The kernel-facts pins run in the default gate (russ, 2026-12-21).
---

The history gate must run each kernel-facts test.

<!-- background -->

**The kernel-facts pins run in the default gate** (russ, 2026-12-21: "Yes,
move the whole family"; this replaces his ruling of 2026-10-18, steps 17.6
and 17.6b, that they run only weekly because they test the kernel, not
dcfs). The kernels are pinned tarballs, so a `kernel_facts_*` result changes
only when its test, its helper, a dcfs library it links or a kernel changes,
and the gate serves a cached pass until then.
