---
id: rule-std-optional-string-view
kind: local
mechanized: repo_shape:absl_std_aliases
audience: [author, style-review]
strength: rule
section: 1.2
order: 10
layout: bullet
title: std::string_view and std::optional
index: style
index_order: 130
index_text: Narrowing Google's C++ rules:
index_label: optional and string_view
---

Code must use `std::string_view` instead of `absl::string_view`. Code must
use `std::optional` instead of `absl::optional`.

<!-- background -->

**`std::string_view`, `std::optional`**, not the `absl::` aliases (none
left in production code).
