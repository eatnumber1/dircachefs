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
version is the exact release read, not a series.

Only a line is wrong: a bare kernel path is allowed (russ, 2026-11-16,
relayed by Brooks: "B. Only line numbers are wrong. A bare path is
allowed."). `tools/repo_shape.py` reports a kernel path followed by
`:LINE` or a range, and nothing else of the form; a citation that backs a
claim about behaviour names the function and the version, which the
reviewer judges.

How to apply (Brooks's reading, 2026-11-16, not russ's words): a line
citation you edit, or one in a comment or paragraph you rewrite, is
converted; the rest stay until then, counted in
`tools/repo_shape_kernel_citations.txt`, a list that only shrinks. A review
finding or a report keeps `file:line` ([cite by
symbol](/docs/rules/style/cite-by-symbol.md) item 3).
