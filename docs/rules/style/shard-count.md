---
id: rule-shard-count
kind: local
mechanized: none
audience: [author, style-review, correctness]
strength: rule
section: 2
order: 160
layout: bullet
title: Shard with shard_count
index: tests
index_order: 150
index_text: Shard with Bazel's `shard_count` (russ, 2026-10-18, step 5.12).
---

A sharded test must use `shard_count`.

<!-- background -->

**Shard with Bazel's `shard_count`** (russ, 2026-10-18, step 5.12). Prefer
`shard_count` for googletest tests (Bazel sets `TEST_TOTAL_SHARDS` and
`TEST_SHARD_INDEX`; googletest splits its cases). A guest test's QEMU
runner forwards both variables and touches `TEST_SHARD_STATUS_FILE`;
pjdfstest splits its file list by the same variables. TLC configurations
cannot shard (12.25), and the style checks are build actions parallelized
by `--jobs`, not `shard_count`.
