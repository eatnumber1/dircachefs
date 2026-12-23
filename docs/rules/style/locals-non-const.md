---
id: rule-locals-non-const
kind: local
mechanized: style_matcher:const_local_value
audience: [author, style-review]
strength: rule
section: 1.2
order: 60
layout: bullet
title: Locals are non-const by default
index: style
index_order: 160
index_with: std-optional-string-view
index_label: non-const locals (russ, 2026-10-11)
---

Locals are non-const by default: no `const` on a local value (it stays on
references and pointers to data owned elsewhere, and on `constexpr`).

<!-- background -->

**Locals are non-const by default** (russ, 2026-10-11, on `const struct
rlimit limit = *current;`): "no const on local scalars (unless needed).
Our default is non-const. Sometimes const is needed or useful to code
readers (for instance to improve thread-safety, or when creating a
reference to someone else's pointer, etc.), but our _default_ is
non-const." So a local value (`int n = ...`, `struct rlimit limit =
...`, `std::string path = ...`) is written without `const`; `const` on a
local says something and the reader should find what: a reference or
pointer to data owned elsewhere that must not be written through
(`const Credentials &caller`, `const char *absl_nullable name`), a value
shared between threads, a `constexpr` constant, or a value whose
immutability a later line relies on (then say so). `misc-const-
correctness` stays denied in `.clang-tidy` for the same reason: it
wants the opposite default. Mechanically: a clang-query matcher
`const_local_value` (a const-qualified local of non-reference,
non-pointer type, excluding `constexpr`, `static`, parameters and
the `gtest_` variables gtest's macros declare) under 25.21's
aspect, with today's sites allowlisted and shrinking (25.20; 706
sites in 270 allowlist lines when 25.45 switched it on, tests included).
