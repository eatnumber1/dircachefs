---
id: rule-no-step-numbers-in-comments
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.9
order: 90
layout: bullet
title: No plan-step number in a comment
index: style
index_order: 510
index_text: No plan-step number in a code comment, nor a follow-up row's sub-step form such as F207.2; a module docstring names its plan step as python-modules says (plan step 25.45 item 4, 2026-10-18, the entry's words, not russ's; sub-step forms and the docstring boundary by Church, the rules foreman, 2026-11-06).
---

**No plan-step number in a code comment** (`.c`, `.cc`, `.h`, `.py`, `.sh`,
`.bzl` and BUILD files): "step 23.2" is a ledger reference that goes stale
and tells the reader nothing about the code; the commit that introduced the
line names the step, and the comment says the non-obvious why. The same
holds for a follow-up row's sub-step forms (`F207.2`, `F207-w2`; two
findings after 2026-10-24,
`docs/plan/notes/mechanization-finding-classes-2026-11-06.md`). A bare row
id (`F207`) is allowed: it is one of the sources
[comments name their source](/docs/rules/style/comments-name-source.md)
lists. A Python module docstring is not a comment here:
[Python modules](/docs/rules/style/python-modules.md) has it name the file's
plan step, so of that note's four module-docstring findings, the two of step
25.97c that asked for a lost step (`site_edit.py` and `site_edit_test.py`)
followed the rules, and the two that flagged a step (25.97c in
`site_edit.py`, F207.2 in `cov_objects_test.py`) went against them (Church,
the rules foreman, 2026-11-06, answering Backus's question).
`tools/repo_shape.py` refuses a new step number in a comment, except those
counted in `tools/repo_shape_step_numbers.txt`, a list that only shrinks;
F571 widens the check to the sub-step forms, and the rule is mechanized
again when it does. Source: plan step 25.45 item 4, from the 2026-10-18
analysis of the review-findings ledger (the entry's words, not russ's); it
replaces the plan step this section once listed as a source.
