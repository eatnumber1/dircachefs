---
id: rule-fuse-keeps-backing-contract
kind: local
mechanized: none
audience: [author, style-review, correctness]
strength: rule
section: 1.12
order: 40
layout: bullet
title: A FUSE operation keeps the backing contract
index: code
index_order: 410
index_with: syscall-helpers-not-in-syscalls
index_note: (russ, 2026-10-10 and 2026-10-17)
---

A FUSE operation must keep the contract of the backing filesystem. When the
contract leaves a choice, the FUSE operation must return the most useful
answer.

<!-- background -->

**Each FUSE operation keeps the backing's contract, and a choice the
contract leaves open gets the most useful answer** (russ, 2026-10-10 and
2026-10-17): moved to `docs/design.md`, "Behave like the backing, only
faster".
