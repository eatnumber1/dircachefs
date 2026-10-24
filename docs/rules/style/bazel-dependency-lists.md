---
id: rule-bazel-dependency-lists
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 3
order: 50
layout: bullet
title: Bazel dependency lists
---

Dependency lists: one per line, sorted (`:local`, `//`, `@`), elements
indented 4 spaces (buildifier's format; no check runs buildifier yet,
`//tools:format_test` covers C/C++ only).
