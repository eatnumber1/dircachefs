---
id: rule-bazel-output-bases
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
purpose: One lane's output base used up the disk's inodes while Integration (then Main) waited to ask before deleting it (2026-10-25).
who: [integration]
applies_when: The disk is short of space or inodes, or you want to clean a Bazel output base.
section: bazel-output-bases
order: 10
layout: bullet
title: Output bases
index: process
index_order: 157
index_text: Integration may clean, without asking, the Bazel output base of a checkout that will never be used again, once no build or run uses it; russ advised against cleaning a live lane's (russ, 2026-10-25).
---

Only Integration may delete the output base of a lane. Integration must not
delete the output base of a live lane. When a run uses an output base,
Integration must not delete the output base.

<!-- background -->

**Integration may clean, without asking, the Bazel output base of a checkout
that will never be used again** (russ, 2026-10-25: "From now on: you own the
bazel output directories, meaning you can clean them at your discretion.", and
"You probably should only clean the output base on lanes that are not being
ever used again."). Why: the root filesystem ran out of inodes that day, one
lane's output base holding 6.4 million of them, while Integration (then called
Main) waited to ask before deleting. First check that no build or run uses the
output base. A live lane's output base is not cleaned, as russ advised: the
next agent there pays a full rebuild, so inode pressure in a live lane goes to
russ. This covers Bazel output bases only, not other caches or working trees.
