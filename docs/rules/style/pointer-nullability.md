---
id: rule-pointer-nullability
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.2
order: 30
layout: bullet
title: Every pointer says whether it may be null
index: style
index_order: 720
index_text: Narrowing Google's C++ rules, split out of larger rules:
index_note: (russ, 2026-10-10)
---

**Every pointer says whether it may be null; a pointer that may not be
null is usually a reference** (russ, 2026-10-10: "all pointers need
either `absl_nullable` or `absl_nonnull`, including both raw pointers
and smart pointers (e.g. `unique_ptr`). If you have a non-nullable
pointer, prefer a reference instead."). `absl/base/nullability.h`
(Abseil 20260817, pinned): the qualifier follows the pointer type,
`Backing* absl_nonnull b`, `const char* absl_nullable name`,
`std::unique_ptr<Connection> absl_nonnull db`,
`absl::StatusOr<Foo* absl_nonnull>`. Order of preference for a
parameter or member that is never null: a reference (`Backing &b`,
`const Credentials &caller`); a pointer only where a reference cannot
go (a member that is reseated, an optional-out parameter that is
present, an owning `unique_ptr`), and then `absl_nonnull`. A pointer
that may be null is `absl_nullable`, and the reader expects a null
check before every dereference of it. For an optional, non-owning,
read-only argument, `absl::optional_ref<const T>`
(`absl/types/optional_ref.h`) is allowed and preferred over
`const T* absl_nullable` (russ, 2026-10-10: "Allow it"): it cannot be
dereferenced without a check and says "optional" in the type. (A
`std::optional<T>` parameter copies; `optional_ref` does not.) A small
trivially copyable T (two words or less) is passed as `std::optional<T>` by
value; `absl::optional_ref<const T>` is for a larger or non-copyable T
(Abseil TotW #234 spirit; orchestrator ruling, 2026-10-18, from the 22.5
round 3 style review: `InterruptionPoint` is a 16-byte `string_view`
wrapper).
`absl_nullability_unknown` is
not used: it is the annotation that says nobody decided. Mechanically:
clang's `-Wnullability-completeness` and
`-Wnullable-to-nonnull-conversion` as errors (7.3's `-Weverything`
set: they stay off the deny-list), which refuse an unannotated pointer
in any file that annotates one; `pointer_without_nullability.query`
(25.21) reports a raw pointer or `unique_ptr`/`shared_ptr` parameter,
field or return type without a qualifier, as a report-only count until
plan step 25.16 annotates the tree and turns it into a gate (today 0
annotations; the report counts them).
