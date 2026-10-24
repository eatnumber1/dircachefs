---
id: rule-no-step-numbers-in-comments
kind: local
mechanized: repo_shape:step_numbers_in_comments
audience: [author, style-review]
strength: rule
section: 1.9
order: 90
layout: bullet
title: No plan-step number in a comment
index: style
index_order: 510
index_text: No plan-step number in a code comment (plan step 25.45 item 4, 2026-10-18; the entry's words, not russ's).
---

**No plan-step number in a code comment** (`.c`, `.cc`, `.h`, `.py`, `.sh`,
`.bzl` and BUILD files): "step 23.2" is a ledger reference that goes stale and
tells the reader nothing about the code; the commit that introduced the
line names the step, and the comment says the non-obvious why. A Python
docstring is a string, not a comment, and is not checked.
`tools/repo_shape.py` refuses a new one, except those counted in
`tools/repo_shape_step_numbers.txt`, a list that only shrinks. Source: plan
step 25.45 item 4, from the 2026-10-18 analysis of the review-findings
ledger (the entry's words, not russ's); it replaces the plan step this
section once listed as a source.
