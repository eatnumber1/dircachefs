---
id: rule-kernel-fact-pins
kind: local
mechanized: [repo_shape:kernel_fact_pins, //tools:kernel_pins_test]
audience: [author, style-review]
strength: rule
section: 1.9
order: 72
layout: bullet
title: What pins a kernel fact
index: style
index_order: 822
index_text: A comment that cites the kernel says which test pins the fact, or what goes wrong if the kernel changes (russ, 2026-12-24).
---

A kernel citation must state whether a test pins the fact.

<!-- background -->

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
