---
id: rule-dont-modify-linux
kind: local
mechanized: none
audience: [author, orchestrator]
strength: rule
section: dont-modify-linux
order: 10
layout: bullet
title: Dont modify linux
index: process
index_order: 300
index_text: Do not modify `~/Sources/linux` or `~/Sources/fuse-generation-qemu` (russ, 2026-09-27).
---

An agent must not change `~/Sources/linux` without the approval of russ. An
agent must not change `~/Sources/fuse-generation-qemu` without the approval
of russ.

<!-- background -->

Do not modify `~/Sources/linux` or `~/Sources/fuse-generation-qemu` (the
kernel patch's test suite, shared with reviewers) unless asked.
