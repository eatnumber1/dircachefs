---
id: rule-no-function-pointers
kind: local
mechanized: style_matcher:function_pointer
audience: [author, style-review]
strength: rule
section: 1.2
order: 80
layout: bullet
title: No function pointers for callables
index: style
index_order: 180
index_with: std-optional-string-view
index_label: no function pointers (russ, 2026-10-11)
---

Code must not use a function pointer or a member pointer for a callable. Code
must take a callable as an `absl::FunctionRef`. Code must store a callable as
an `absl::AnyInvocable`.

<!-- background -->

**No function pointers or pointers to members for callables** (russ,
2026-10-11, on `Scope`'s `void (ProtocolEvents::*begin)(...)` in
protocol_events.h: "In general function pointers should not be used,
absl::FunctionRef or absl::AnyInvocable are almost always the better
choice."). A callable that is only called within the call it is passed
to is an `absl::FunctionRef` parameter; one that is stored and called
later is an `absl::AnyInvocable` (owning, move-only); a pointer to
member bound to an object is `absl::bind_front(&T::f, &obj)` handed to
one of those. `Scope` is the example: its `begin` is called once in the
constructor (a `FunctionRef`), its `end` is kept for the destructor (an
`AnyInvocable` member bound to the events object, which outlives the
scope). The one exception the rule once tolerated, a table of captureless callbacks that gtest's `ValuesIn` copies (where an `AnyInvocable` cannot go and a `FunctionRef` into a temporary table entry would dangle), no longer exists in the tree. Mechanically: `tools/style_matchers/function_pointer.query` reports a function pointer or a pointer to a member function in a parameter, field, variable or alias (the canonical type is read), with no allowlist.
