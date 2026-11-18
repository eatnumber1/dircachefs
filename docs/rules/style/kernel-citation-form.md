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
index_note: (russ, 2026-10-17; russ, 2026-11-16, relayed by Brooks)
---

**A kernel citation gives the path in the kernel tree, never a line
outside a review or a report ([cite by
symbol](/docs/rules/style/cite-by-symbol.md) item 3), and the kernel
version it was read at (once per comment); the form to use adds the
symbol, e.g. `fs/ext4/namei.c:ext4_rename` (Linux v6.18.59), and a bare
path is allowed; never a path on a developer's machine.** russ, 2026-10-17:
"Yes."; and 2026-11-16, relayed by Brooks: "Remember that we are moving
away from line number citations, since that creates reviewer churn. It is
kernel-version + file:function." and "B. Only line numbers are wrong. A
bare path is allowed." The version is the exact release read, not a series
(Main's decision, 2026-11-01, on [cite by
symbol](/docs/rules/style/cite-by-symbol.md), and Main's ruling of
2026-11-17 on row F1035: "the exact release once plus the symbol and no
line").

`tools/repo_shape.py` reports a kernel path followed by `:LINE` or a range,
and a path on a developer's machine into the kernel tree, with the two
exceptions and the baseline below. A review or a report keeps `file:line`
([cite by symbol](/docs/rules/style/cite-by-symbol.md) item 3): the files
`KERNEL_LINE_EXEMPT` names (`docs/plan/review-fixes.md`,
`docs/plan/audits/`, run logs, and notes named as reports, audits or, in a
subdirectory of `docs/plan/notes/`, reviews). A line citation of a path
QEMU's tree also has (`block/`, `net/`, `crypto/` and `include/net/` in
QEMU v11.0.3) passes when the first version after it, on its line or the
next and before the next kernel path or line citation, is written
`QEMU vX.Y.Z`. The symbol and the version are not checked. The check
skips the lines counted in `tools/repo_shape_kernel_citations.txt`, a list
re-baselined when the check was inverted on 2026-11-16, from 219 lines
without a line to 918 lines with one, then to 1030 with the lines main had
added when the change was rebased onto it on 2026-11-18; it only shrinks from
there.

How to apply (Brooks's reading, 2026-11-16, not russ's words): a citation
that backs a claim about behaviour names the function and the version,
which the reviewer judges. A line citation you edit, or one in a comment
or paragraph you rewrite, is converted; the rest stay until then.
