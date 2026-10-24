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
index_text: Do not modify `~/Sources/linux`, `~/Sources/libfuse` or `~/Sources/fuse-generation-qemu`; copy borrowed files in full (russ, 2026-09-27).
---

Do not modify `~/Sources/linux`, `~/Sources/libfuse` or
`~/Sources/fuse-generation-qemu` (the kernel patch's test suite, shared
with reviewers) unless asked.
