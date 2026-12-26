---
id: rule-matchers-over-booleans
kind: local
mechanized: none
audience: [author, style-review, correctness]
strength: rule
section: 2
order: 90
layout: bullet
title: Matchers over booleans
index: tests
index_order: 200
index_with: googletest
---

A test must check a value with a matcher instead of a boolean.

<!-- background -->

**Matchers over booleans.** `EXPECT_THAT(value, Matcher)` with gMock
(`Contains`, `ElementsAre`, `UnorderedElementsAre`, `HasSubstr`, `Field`,
`Property`, `Pointee`) and the status matchers `IsOk()`, `IsOkAndHolds(m)`
and `StatusIs(code, message_matcher)`, over `EXPECT_TRUE`/`EXPECT_EQ` on a
computed boolean or a hand-formatted string, because the failure prints
the whole value and the expectation: `EXPECT_THAT(LinkDentry(ctx_, dir,
"s", old.id), IsOk())` shows the status and its message,
`EXPECT_TRUE(s.ok())` shows `false`. The status matchers exist today:
`absl/status/status_matchers.h` (21 files include it; `IsOk()`,
`IsOkAndHolds` and `StatusIs` are used about 900, 460 and 130 times) and
`bedrock/testonly/assert_ok_and_assign.h`, which adds `ASSERT_OK_AND_ASSIGN`
(the pinned Abseil has none). Three `EXPECT_TRUE(x.ok())` remain, for 7.5
to convert. Shell guest tests do the same by hand: a FAIL line prints the
observed and the expected value (`fail "$1-mnt" "backing reads: vdb $b_vdb
-> $a_vdb"` in `check_cold`).
