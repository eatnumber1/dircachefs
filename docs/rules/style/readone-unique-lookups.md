---
id: rule-readone-unique-lookups
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.2
order: 240
layout: bullet
title: ReadOne is for unique lookups only
index: style
index_order: 280
index_with: std-optional-string-view
index_label: `ReadOne`
---

Code may use `ReadOne` only for a unique lookup.

<!-- background -->

**`ReadOne` is for unique lookups only** (`metadata_cache.cc`): a primary
or unique key, an aggregate, or `LIMIT 1`. It stops after the first row
(no step to find the end: one statement step less per lookup, and
`test/qemu/guest/syscall_budgets.txt` counts steps), so a second row would
go unnoticed. A query that could return several and must check uses
`ForEachRow` with `LIMIT 2` (`ParentOf`). There is no debug-only second
step: it would restore the step the budgets count (a count the same in
any build, the guests' -O2 daemon included); the checking build (26.2)
is the place for one.
