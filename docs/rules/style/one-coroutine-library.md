---
id: rule-one-coroutine-library
kind: local
mechanized: style_matcher:coroutine_promise
audience: [author, style-review]
strength: rule
section: 1.5
order: 60
layout: block
title: One coroutine library
index: code
index_order: 1090
index_text: Only a coroutine library defines a promise type or an awaiter.
---

Only a coroutine library may define a promise type or an awaiter.

<!-- background -->

**Promise types and awaiters are ringwork's.** Google's C++ style guide says the
same of its own: use the coroutine libraries that the project has approved, and
write no promise type or awaitable. A promise decides where a coroutine goes on
and what cancels it, and an awaiter decides what the thread does meanwhile. A
second kind goes round what `co` promises (a buffer that the kernel still writes
to is never dropped), and round the checks of
[blocking calls](/docs/rules/style/no-blocking-in-coroutines.md), which know
`co::Blocking` and `co::OnRing` by name.

The matcher `@bedrock//tools/style_matchers:coroutine_promise.query` reports
each one. The library lists its own in the allowlist of its
`style_checks_test()`.
