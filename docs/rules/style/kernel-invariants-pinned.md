---
id: rule-kernel-invariants-pinned
kind: local
mechanized: none
audience: [author, style-review, correctness]
strength: rule
section: 2
order: 180
layout: bullet
title: Kernel invariants are pinned by a test
index: tests
index_order: 170
index_text: Every kernel invariant dcfs relies on is pinned by a native `kernel_facts_test` case citing `path:line` (russ, 2026-10-18: "add a test").
---

**Every kernel invariant dcfs relies on is pinned by a test** (russ,
2026-10-18: "For this and everything else that we're relying on kernel
invariants like this, add a test. I think we have a CI stage for
kernel-invariant properties like this? (it's where O_DIRECT and inotify are
tested)"). A cited kernel invariant that lets dcfs skip work or decide a
result is pinned by a native `kernel_facts_test` case citing `path:line`
(Linux v7.3-rc7). The weekly job (`rule-kernel-facts-weekly`) runs these, so
a kernel change surfaces there. Step 25.46 audits the existing reliances.
