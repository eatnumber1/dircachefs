---
id: rule-do-thing-handle-return
kind: local
mechanized: [style_matcher:happy_path_nested, style_matcher:status_uninitialized, //tools:style_checks_test]
audience: [author, style-review]
strength: rule
section: 1.6a
order: 20
layout: bullet
title: Do the thing, handle the failure, go on
index: style
index_order: 770
index_text: Function shape, split out of larger rules:
index_note: (russ, 2026-10-10)
---

Code must handle a failure after the failed call. The handled failure must
end in a return. Code must not contain an `else` after a return. The happy
path must not be nested.

<!-- background -->

**Do the thing; if it broke, handle and return; do the next thing**
(rule). russ, 2026-10-10: "The general form for code should be:

```c++
do thing;
if (thing broke) {
  handle error
  return error code;
}
do next thing;
```

So the happy path is the unindented one. Then, if you don't need
special logic for handling the error, you can get rid of the `if` using
RETURN_IF_ERROR or ASSIGN_OR_RETURN. But the 'do thing, handle error,
do next thing' pattern is the pattern to follow." Preconditions and
invariants are `RET_CHECK`s at the top, which are the same shape with
the handling folded in. After them the body reads top to bottom as the
sequence of effects; every failure is handled right after the call that
can produce it, in an `if` that ends with a `return`, so there is no
`else`, no `if (ok) { next thing }` nesting, and no `status` carried
across statements to be checked later. A happy path that is indented
is failure handling written in the wrong place: move it.
