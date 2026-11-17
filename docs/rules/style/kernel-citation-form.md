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
index_note: (russ, 2026-10-17 and 2026-11-16)
---

**A kernel citation gives the path in the kernel tree and the symbol, never
a line, and the kernel version it was read at (once per comment), e.g.
`fs/ext4/namei.c:ext4_rename` (Linux v6.18.59); never a path on a
developer's machine.** russ, 2026-10-17: "Yes."; and 2026-11-16, relayed by
Brooks: "Remember that we are moving away from line number citations, since
that creates reviewer churn. It is kernel-version + file:function." The
version is the exact release read, not a series. A line moves with every
patch release and a reviewer must re-find it, while the symbol stays put
(as for this repository: [cite by
symbol](/docs/rules/style/cite-by-symbol.md)). Existing line citations
convert as the files that hold them are touched, not in a sweep; repo_shape
counts them in `tools/repo_shape_kernel_citations.txt`, a list that only
shrinks. A review finding and a report describe one tree and keep
`file:line`.
