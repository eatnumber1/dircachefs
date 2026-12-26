---
id: rule-span-of-factory
kind: local
mechanized: repo_shape:unsafe_buffer_pragma
audience: [author, style-review]
strength: rule
section: 1.2
order: 215
layout: bullet
title: A span of a pointer and a count comes from SpanOf
index: style
index_order: 236
index_with: std-optional-string-view
---

A pointer and a count from outside (argv, kernel, libc, SQLite) become a
span only through `dcfs::SpanOf` (`bedrock/span_of.h`), the one home of the
unsafe_buffer_usage pragma.

<!-- background -->

**-Wunsafe-buffer-usage goes on with -Weverything (step 7.3), and the one
place that silences it is `bedrock/span_of.h`.** russ, 2026-12-22, asked whether the exemption may be
used for turning a pointer and a count into a span and nowhere else:
"Yes, using a factory function like your example." The factory is for a
pointer and a count we are given (main's argv, a buffer the kernel or libc
filled, SQLite); a buffer of ours has a container, which makes its own
span. `Load<T>` and `Store<T>` in the same header copy a struct in and out of
a byte span, so that no one casts `span.data()`. `repo_shape.py`
(`unsafe_buffer_pragma`) refuses the pragma in any other C or C++ file.
