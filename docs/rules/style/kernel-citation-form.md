---
id: rule-kernel-citation-form
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.9
order: 70
layout: bullet
title: How to cite the kernel
index: style
index_order: 820
index_with: comments-explain-why
index_note: (russ, 2026-10-17)
---

**A kernel citation gives the path in the kernel tree, the line, the symbol,
and the kernel version it was read at (once per comment), e.g.
`fs/ext4/namei.c:1768` (Linux v6.18.59, `ext4_rename`); never a path on a
developer's machine.** russ, 2026-10-17: "Yes." The version is the exact
release read, not a series, and the symbol is there because the patch release
floats and the line moves with it (russ, 2026-11-01, on
[cite by symbol](/docs/rules/style/cite-by-symbol.md)). In one comment, a
bare `path:line` inside a range already cited there with its symbol and
version inherits both: after `fs/locks.c:2940-2985` (Linux v7.3-rc7,
`lock_get_status`), `fs/locks.c:2981` alone resolves to one kernel text,
which is what the version and symbol are for (Church, the rules foreman,
2026-11-06, answering a review that flagged such citations).
