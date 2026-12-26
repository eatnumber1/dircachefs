---
id: rule-function-shape-mechanized
kind: local
mechanized: [style_matcher:happy_path_nested, style_matcher:status_uninitialized, //tools/style:allowlist_test, //dcfs/testonly:sql_simple_test]
audience: [author, style-review]
strength: rule
section: 1.6a
order: 110
layout: bullet
title: Function shape, the checks
index: style
index_order: 960
index_with: adl-hooks-hidden-friends
index_label: Function shape: the checks
---

Function shape: no `else` after a return, cognitive complexity of at most 15
(never raise it without russ), a `Status` local declared with its initializer,
no `if (x.ok())` holding 3+ statements.

<!-- background -->

**Mechanically** (25.21, 1.1): clang-tidy's `readability-else-after-return`
(which covers `return`, `break`, `continue` and `throw`),
`readability-misleading-indentation` and
`readability-function-cognitive-complexity` with `Threshold: 15` (tighten
as the tree allows, never loosen without russ; a finding reads "break up
this function"; the complexity of a macro's expansion is not counted).
`status_uninitialized.query` fails on a `Status` or `StatusOr` local
declared without an initializer (the ones of the day it was switched on are
in `tools/style_checks_allow.txt`), and
`happy_path_nested.query` an `if (x.ok())` with three or more statements in
its block, directly in a function body. The accumulator preference is not
enforced.

**Readability may cost instructions** (russ, 2026-12-24, asked "May
readability win when the two conflict? I'd suggest that a change which makes
the code clearly simpler may cost up to 2% more instructions per operation, as
long as the commit says so. Disk accesses and wake-ups would stay
untouchable. Is that all right with you?": "Yes"). The pins of
`dcfs/testonly/instruction_pins.*` stay exact to 1%; the raise needs its
`Grows:` line as before. A listed function's row in
`tools/style_checks_allow.txt` holds its measured complexity and only goes
down: a function that gets worse fails with the two numbers.

**SQL complexity** (russ, 2026-12-24, on "Should we have a SQL complexity
ratchet?": "ok"). A statement, a trigger or a C++ function (over the
statements it names itself) with more than 7 JOINs, subqueries, compound
parts, CASE branches and conditions joined by AND or OR has a row in
`dcfs/testonly/sql_complexity.txt` with its exact number, which only falls:
`dcfs/testonly/sql_simple_test.cc` refuses a higher one naming both numbers,
a lower one as stale with the line to write, and a new one above 7 with the
fix, to split the logic: a join or a condition fewer, not the text.
