---
id: rule-enum-class
kind: local
mechanized: //tools:style_checks_test
audience: [author, style-review]
strength: rule
section: 1.4
order: 10
layout: block
title: Enums are enum class
index: style
index_order: 330
index_with: types-over-comments
---

`enum class`, nested inside the type it belongs to when it belongs to one,
converted when touched; `cppcoreguidelines-use-enum-class` fails an unscoped
one.

<!-- background -->

`enum class`, nested inside the type it belongs to when it belongs to one
(`struct LookupResult { enum class Kind { kFound, ... }; Kind kind; };`),
converted when touched. The four nested unscoped `enum Kind`s were
converted in step 25.1. A scoped enum has no `operator<<`, so
`RET_CHECK_EQ/NE` print its underlying value (`RetCheckStreamable`).
