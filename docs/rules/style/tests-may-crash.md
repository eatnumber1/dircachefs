---
id: rule-tests-may-crash
kind: local
mechanized: none
audience: [author, style-review, correctness]
strength: rule
section: 1.6b
order: 20
layout: bullet
title: Tests may crash on what is not under test
index: tests
index_order: 100
index_text: Tests may crash on what is not under test, but ASSERT/EXPECT only the property under test (russ, 2026-10-09/11).
---

When the setup of a test fails, the test may crash. An `EXPECT_*` or an
`ASSERT_*` should check a tested property.

<!-- background -->

**Tests may crash on what is not under test, and must not ASSERT it**
(russ, 2026-10-09): "crashes are permitted in tests when invariants
fail that aren't under test ... The inverse applies too. Don't
ASSERT/EXPECT properties that aren't under test ... there's a clear
distinction between 'the test failed' and 'the infrastructure failed to
run the test'." Setup that is not under test uses Abseil's plain
`CHECK`/`CHECK_OK` and, for a `StatusOr`, `CHECK_OK_AND_ASSIGN(lhs,
expr)` in the style of `ASSIGN_OR_RETURN` (russ: no custom helper
beyond that macro; "googletest understands the difference between 'the
process crashed' and 'ASSERT/EXPECT failed'"). `CHECK_OK` for setup is a
rule of thumb (section 1.6, item 6): `ASSERT_THAT(..., IsOk())` on a setup
line is also fine. `ASSERT_*`/`EXPECT_*` are for the property the test is
about.
