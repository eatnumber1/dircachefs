---
id: rule-googletest
kind: local
mechanized: none
audience: [author, style-review, correctness]
strength: rule
section: 2
order: 60
layout: bullet
title: GoogleTest
index: tests
index_order: 180
index_text: Test conventions: googletest fixtures, extend an existing test or write a new one by cost, matchers over booleans.
---

The name of a test must state a behaviour. A test must not carry the
`DISABLED_` prefix. When a guest filesystem lacks a capability, a test may
skip with a reason.

<!-- background -->

**GoogleTest.** `TEST_F(<Subject>Test, ...)` with a fixture (220 of 299
tests; plain `TEST` 79); a `PascalCase` sentence for the behavior
(`RecycledInodeNumberGetsANewRow`). No `DISABLED_` (0 uses): fix or
delete. Check with matchers and `EXPECT_*` (the next three bullets).
`GTEST_SKIP() << reason` when the guest filesystem lacks a capability (23
uses).
