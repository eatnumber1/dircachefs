---
id: rule-authoritative-model
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.1
order: 40
layout: bullet
title: A check works from the authoritative model
index: code
index_order: 360
index_text: A tool or check works from the authoritative model of its input (the compiler, `bazel query`, git plumbing, a real parser); text matching only where the model cannot answer, with the reason beside it (russ, 2026-10-19: "If you want to come up with fewer rules that are more broad, that's ok too").
---

A tool must read an input through the authoritative model of the input. When
the authoritative model lacks an answer, a tool may match text with a comment
on the reason.

<!-- background -->

**A tool or check works from the authoritative model of its input** (russ,
2026-10-19: "If you want to come up with fewer rules that are more broad,
that's ok too", after 25.58's macro scan matched text where clang had the
answer): the compiler (AST matchers, clang-tidy checks and plugins,
preprocessor callbacks) for C++, `bazel query`, `cquery` and aspects for
the build graph, git plumbing for history, a real parser for each file
format. Text matching over an input with such a model is allowed only where
the model cannot answer, with the reason written beside the code. Signs of
re-deriving the model: the tool carries its own parser of the language
(header-guard detection, include parsing), or needs a meta-check to keep
its input list complete.
