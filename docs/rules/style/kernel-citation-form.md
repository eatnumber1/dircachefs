---
id: rule-kernel-citation-form
kind: local
mechanized: [repo_shape:kernel_citation_form, repo_shape:kernel_fact_pins, //tools:kernel_pins_test]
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

A kernel citation must name the path and the version. A kernel citation
should name the symbol. A kernel citation must not name a line. A kernel
citation must state whether a test pins the fact.

<!-- background -->

**A kernel citation gives the path in the kernel tree, never a line
outside a review or a report ([cite by
symbol](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/style/cite-by-symbol.md) item 3), and the kernel
version it was read at (once per comment); the form to use adds the
symbol, e.g. `fs/ext4/namei.c:ext4_rename` (Linux v6.18.59), and a bare
path is allowed; never a path on a developer's machine.** russ, 2026-10-17:
"Yes."; and 2026-11-16, relayed by Brooks: "Remember that we are moving
away from line number citations, since that creates reviewer churn. It is
kernel-version + file:function." and "B. Only line numbers are wrong. A
bare path is allowed." The version is the exact release read, not a series
(Main's decision, 2026-11-01, on [cite by
symbol](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/style/cite-by-symbol.md), and Main's ruling of
2026-11-17 on row F1035: "the exact release once plus the symbol and no
line").

`//tools/repo_shape` reports a kernel path followed by `:LINE` or a range,
and a path on a developer's machine into the kernel tree, with the two
exceptions and the baseline below. A review or a report keeps `file:line`
([cite by symbol](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/style/cite-by-symbol.md) item 3):
`docs/plan/review-fixes.md`, `docs/plan/audits/`, run logs, and notes named as
reports, audits or, in a subdirectory of `docs/plan/notes/`, reviews. A line
citation of a path QEMU's tree also has (`block/`, `net/`, `crypto/` and
`include/net/` in QEMU v11.0.3) passes when the first version after it, on its
line or the next and before the next kernel path or line citation, is written
`QEMU vX.Y.Z`. The symbol and the version are not checked. The check skips the
lines counted in `tools/repo_shape_kernel_citations.txt`, a list re-baselined
when the check was inverted on 2026-11-16, from 219 lines without a line to 918
lines with one, then to 1030 with the lines main had added when the change was
rebased onto it on 2026-11-18; it only shrinks from there.

How to apply (Brooks's reading, 2026-11-16, not russ's words): a citation
that backs a claim about behaviour names the function and the version,
which the reviewer judges. A line citation you edit, or one in a comment
or paragraph you rewrite, is converted; the rest stay until then.

**A kernel fact the code rests on is pinned or read** (russ, 2026-12-24, by
way of Main: "Yes, some sort of mechanical enforcement I want"; F3102 cited
four kernel facts, two had no test, and nobody noticed). A comment block of a
product source (`dcfs/*.cc`, `*.h`, `*.sql`; no test, nothing under
`testonly/`, nothing under `released_schemas/`, whose frozen copies of
`schema.sql` may not be edited) that cites a kernel file carries `Pinned: Suite.Case` (a case
that runs the fact without dcfs, in a test target that reaches none of the
daemon's labels, on every kernel we claim, before a landing or at night) or
`Read, not pinned: WHAT` (what goes wrong if the kernel changes, or `nothing
rests on it` for a block that only explains). The reference stays: russ,
2026-12-25: "If the kernel reference is helpful for understanding, I'd like it
to be there", so the refusal says to keep it and add one of the forms. A
block with neither is counted in `tools/repo_shape_kernel_pins.txt` by the
kernel files and functions it cites (a block that moves keeps its row), a
list that only shrinks; several blocks of one fact each carry the bare
`Pinned: Suite.Case`. `//tools/repo_shape` (`kernel_fact_pins`) reads the form and
the list. `//tools:kernel_pins_test` reads the build graph: the case exists,
a target that holds it reaches no label of `tools/kernel_fact_dcfs.txt`
by any edge of `//tools:test_graph`, and such a target runs on each kernel of
`KERNEL_RELEASES`, before a landing or every night.
