---
id: rule-existing-retry-loops
kind: local
mechanized: repo_shape:waiting_loops
audience: [author, style-review, correctness]
strength: rule
section: 1.12
order: 60
layout: bullet
title: Existing retry loops
index: code
index_order: 460
index_with: backing-syscalls-only-in-backing
---

The existing retry loops are counted per file in
`tools/repo_shape_waiting_loops.txt` and listed in
`docs/plan/notes/retry-loops-2026-10-10.md` for russ's ruling; the count only
shrinks.

<!-- background -->

**Existing loops** are listed in `docs/plan/notes/retry-loops-2026-10-10.md`
for russ's ruling; the list only shrinks. The ones no comment excuses yet
are counted per file in `tools/repo_shape_waiting_loops.txt`, which only
shrinks too.
