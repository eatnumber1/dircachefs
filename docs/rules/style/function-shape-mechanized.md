---
id: rule-function-shape-mechanized
kind: local
mechanized: [style_matcher:happy_path_nested, style_matcher:status_uninitialized]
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
