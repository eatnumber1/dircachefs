---
id: rule-integer-types
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.2
order: 210
layout: bullet
title: Integer types
index: style
index_order: 900
index_with: adl-hooks-hidden-friends
---

**Integers**: `int64_t` row ids (`using InodeId = int64_t;`,
`metadata_cache.h:56`), `uint64_t` node ids, generations and backing
inode numbers, `size_t` sizes, `off_t` offsets, `int` for flags and errnos
(a descriptor is a `FileDescriptor`, see Ownership).
