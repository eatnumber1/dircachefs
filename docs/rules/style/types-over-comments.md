---
id: rule-types-over-comments
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.4
order: 20
layout: block
title: Express invariants in types, not comments
index: style
index_order: 320
index_text: Express invariants in the type system, not in comments (russ, 2026-10-17: "It's easy to ignore a comment. The compiler enforces types.").
---

Code must express an invariant with a type instead of a comment. Code must hold
an optional value in a `std::optional`. Code must not use a sentinel for an
absent value.

<!-- background -->

Express invariants in the type system, not in comments. A field meaningful
only for some kinds or states is modelled with types (a distinct kind, or
a separate type per state that carries only its own fields, such as a
result type returned only on that path), so the compiler stops a read
where it means nothing; a comment like "For kX: ..." is not enough.
russ, 2026-10-17: "It's easy to ignore a comment. The compiler enforces
types. Express it in the type system."

A value that may be absent is a `std::optional` (for a string,
`std::optional<std::string_view>`), not a value that is empty or null by
convention: the type says it may be missing, and every reader must check
it. Ruling from the 22.5 style review, made by the orchestrator under
russ's "Express it in the type system" above.

Absence and emptiness are different states. Use `std::optional<T>` for a
value that may be absent only when `T` has no empty or default value that
could be mistaken for absence. Otherwise make the empty value
unrepresentable (a strong type whose constructor rejects it, `consteval`
for literals) or split the function, so each state the type allows is one
the code means. If empty is itself a meaningful value distinct from
absent, say what it means at the declaration.

No in-band sentinels. A value that may be absent is `std::optional<T>`,
and `T` cannot represent the sentinel: a strong type whose constructor
rejects it (a node ID rejects 0, which FUSE reserves; a pid type has no
0). Values from outside (kernel, database) enter through a factory
returning `absl::StatusOr<T>`; constants through a `consteval`
constructor. A type may hold a sentinel internally for storage (a
moved-from file descriptor's -1) only if no caller can observe or
compare against it. Convert syscall-boundary sentinels (-1, 0, pid 0)
into types immediately. Evidence: the `DcfsMount` `pid_ = 0` bug
(`kill(0, SIGKILL)`) found by the 25.34 review. russ, 2026-10-17: "I agree
with your style language" (the numeric part: "Yes").
