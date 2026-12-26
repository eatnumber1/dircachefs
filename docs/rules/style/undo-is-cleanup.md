---
id: rule-undo-is-cleanup
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.6a
order: 50
layout: bullet
title: Undo is an absl::Cleanup
index: style
index_order: 930
index_with: adl-hooks-hidden-friends
---

Code must undo a step with an `absl::Cleanup`. An error branch must not
contain an undo.

<!-- background -->

**Undo is an `absl::Cleanup` declared right after the thing it undoes,
and success cancels it** (rule). Each early return then undoes exactly
what happened before it with no code of its own, and the commit point
is the one `std::move(x).Cancel()` line. Hand-written undo in an error
branch (`if (!status.ok()) { RestoreRoot(saved); return status; }`) is
the shape to refuse.
