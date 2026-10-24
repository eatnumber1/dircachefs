---
id: rule-optional-ref-arguments
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.2
order: 250
layout: block
title: Optional read-only arguments
---

An optional, non-owning, read-only argument is `absl::optional_ref<const T>`,
not `const std::optional<T>&`, except that a small trivially copyable T (two
words or less) is passed as `std::optional<T>` by value (above; orchestrator
rulings, 2026-10-18).
