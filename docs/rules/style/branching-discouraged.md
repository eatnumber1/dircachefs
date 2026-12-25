---
id: rule-branching-discouraged
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.10
order: 20
layout: bullet
title: Branching is discouraged
index: code
index_order: 300
index_with: one-abstraction-over-variants
---

**Branching is discouraged, not forbidden**: sometimes a branch is
necessary. Every branch is another path to understand and to test
separately, so look for the shape that needs none before writing one:
- **Inject dependencies and use small fakes** instead of test-only
  conditionals: never `if (!in_test) talk_to_db()`. Production has zero
  test-only branches (`AGENTS.md`: fakes, not mocks; no code path exists
  only so a test can run outside the guest; the tests section, "Fakes, not
  mocks" and the 25.4 rules). `Context::now` is a function that
  gives the time: the kernel's in production, a fake clock's in a test, and no
  code asks which.
- **Use the numeric or structural properties of values** so the absent or
  "off" case needs no test: `int num_foos = 0` rather than
  `optional<int>` when zero is the right absent value (it is not always:
  say so when zero means something else); `options.quota = INT_MAX` to turn
  a quota off with no `if` anywhere; an empty set that every loop handles
  for free; a no-op implementation of an interface instead of a null
  check: `Context::events` is `&NoProtocolEvents()` (every method does
  nothing) in production, so no call site tests it for null.
- **A table over an if-chain** where a table fits (the `SWAPS` and
  `REPLACEMENTS` dictionaries of `tools/mutation/operators.py`), and one
  object built once over variants (the first rule).
