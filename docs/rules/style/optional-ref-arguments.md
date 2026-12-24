---
id: rule-optional-ref-arguments
kind: local
mechanized: style_matcher:optional_ref_argument
audience: [author, style-review]
strength: rule
section: 1.2
order: 250
layout: block
title: Optional read-only arguments
index: style
index_order: 750
index_with: pointer-nullability
index_note: (orchestrator ruling, 2026-10-18)
---

An optional, non-owning, read-only argument is `absl::optional_ref<const T>`,
not `const std::optional<T> &`; a small trivially copyable T is by value.

<!-- background -->

An optional, non-owning, read-only argument is `absl::optional_ref<const T>`,
not `const std::optional<T>&`, except that a small trivially copyable T (two
words or less) is passed as `std::optional<T>` by value (above; orchestrator
rulings, 2026-10-18).
