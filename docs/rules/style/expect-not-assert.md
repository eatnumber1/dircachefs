---
id: rule-expect-not-assert
kind: local
mechanized: none
audience: [author, style-review, correctness]
strength: rule
section: 2
order: 80
layout: bullet
title: EXPECT, not ASSERT
index: tests
index_order: 270
index_with: test-against-minimum-kernel
---

A test must use `EXPECT_*` instead of `ASSERT_*`. When a later check depends
on a value, a test may check the value with `ASSERT_*`.

<!-- background -->

**`EXPECT_*`, not `ASSERT_*`**, unless continuing would use an invalid
value or make the later checks meaningless: `ASSERT_OK_AND_ASSIGN(InodeId
f, Id("f"))` for a value the test goes on to use, and `ASSERT_EQ(ro.error,
0)` on the opens whose handles every later line releases. Everything else
(`EXPECT_EQ(Release(f, ro_fh).error, 0)` and the lines after it) is
`EXPECT_*`, so that one failure does not hide the next. (Today
`ASSERT_THAT` is used about as often as `EXPECT_THAT` (854 and 860):
conversion of the existing tests is 7.5/7.5b.)
