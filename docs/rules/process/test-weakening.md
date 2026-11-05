---
id: rule-test-weakening
kind: local
mechanized: //tools:weakens_tool
audience: [author]
strength: rule
section: test-weakening
order: 10
layout: block
title: Test weakening
index: process
index_order: 800
index_text: The history check lists every deleted test case and every changed expected value in a diff and refuses the commit unless it carries a Weakens: trailer with a reason for russ to judge (russ, 2026-10-29: "yes"; reopened 2026-11-04: "Yes, I agree").
---

**A commit that deletes a test case or changes an expected value does not
merge without a `Weakens:` trailer whose reason russ judges.** The history
check (F282, `docs/plan/followups.tsv`) lists every deleted test case and
every changed expected value in each commit of the slice and refuses the
commit unless it carries the trailer.

The check is the `weakens` check of the history check
(`tools/agents/README.md`, "History check"): main's copy of the gate runs
`//tools:weakens_tool` from the gate checkout over `base..HEAD`.

- Only test files count (`test_first::IsTestFile`, `tools/test_first.h`):
  the same files the test-first check treats as tests.
- A deleted test case is a removed line declaring a gtest `TEST`, `TEST_F`,
  `TEST_P` or `TYPED_TEST`, a Python `def test_`, a shell test function, or
  a Starlark test macro call in a BUILD file, not re-added with the same
  name anywhere in the same commit.
- A changed expected value is a removed assertion line (`EXPECT_*`,
  `ASSERT_*`, `self.assert*`, an expected-output literal) paired with an
  added line in the same file that differs only in a literal or an
  operator.

Exit 0: no findings, or every commit with findings carries a non-empty
`Weakens: REASON` trailer, and the report names each finding and each
reason. Exit 3: the report names each finding (commit, file, line, old and
new text) without a waiver; the author answers russ's question and amends
the commit or its reason. Any other exit is no verdict.

The trailer is the author's, one per commit, a line of the commit body:
`Weakens: REASON`. The reason says what is being judged and why the
weakening is right (the test was wrong, the behavior it pinned was a bug,
the case is covered elsewhere); russ reads it, and a reason he rejects is
a finding the author fixes. The check cannot tell a true reason from an
invented one, as the `Russ-approved:` lines cannot.

Why: russ asked for the check on 2026-10-29 ("yes") and agreed to reopen it
on 2026-11-04 ("Yes, I agree") when the 2026-10-30 process cut of the
history checks was revisited.
