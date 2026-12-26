---
id: rule-first-review-rulings
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.6a
order: 90
layout: bullet
title: Rulings from the first style review
index: style
index_order: 800
index_with: do-thing-handle-return
index_note: (orchestrator ruling, 2026-10-10)
---

When a function repeats the error handling of several calls, a helper must
handle the calls. When a second step is conditional, a helper must make the
second step. When a destructor ends the work of a scope, code must not end
the work before an early return. Code must assert an invariant with
`RET_CHECK` instead of a comment.

<!-- background -->

**Rulings from the first style review (25.15; orchestrator's rulings,
2026-10-10, under russ's "use your judgement"; russ may override any):**
1. When one function handles the same failure after several calls, the
   calls move into a helper returning `Status`/`StatusOr` written with
   `RETURN_IF_ERROR`/`ASSIGN_OR_RETURN`, and the caller handles the
   failure once. A lambda that captures and changes the caller's
   locals, or a copied handler, is the sign.
2. A type whose destructor does the scope-exit work (`Mutation`
   ends itself) is the Cleanup: no explicit call before an early
   return. An explicit call only where the work must happen before
   later code in the same scope, with a comment saying what must
   follow it.
3. A conditional second step (`if (s.ok()) s = Next();`) becomes a
   helper written with `RETURN_IF_ERROR`, even for one use: a free
   function in the `.cc`'s anonymous namespace when the public
   interface suffices.
4. Two statuses that may both fail are never joined (russ,
   2026-10-10: "If two statuses may fail, it's often ok to just return
   the first. Usually, the second is a consequence of the first so is
   less useful anyway. Don't try to join Statuses."). Return the first;
   the second is returned only when the first succeeded. No
   "additionally, ... failed" builders, no `Status::Update`.
5. A bare call of a cannot-fail wrapper carries no "cannot fail"
   comment (1.5 says why). Where such a call silently ignores some
   inputs, the first question is whether the input can arrive at all;
   if a configuration we may adopt makes it possible, the wrapper
   checks and returns a `Status` (russ, 2026-10-10: `setfsuid`,
   `setfsgid`); if it is a true invariant, it is asserted as a guard
   (`RET_CHECK_NE`), never described in a comment (russ: "This kind of
   case deserves a RET_CHECK_NE rather than a comment").
6. A Cleanup is declared `absl::Cleanup name = [captures] { ... };`
   (Abseil's documented form, no empty parameter list).
7. A body that must hand its `Status` to a decision made after it (a
   short listing whose result the caller checks later) is a helper
   taking the output container by reference, not an immediately
   invoked lambda. Ruling from the 22.5 style review, made by the
   orchestrator under russ's rulings above.
