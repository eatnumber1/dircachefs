---
id: rule-design-test-first
kind: local
mechanized: none
audience: [author]
strength: rule
purpose: The same bug cannot come back unnoticed, and it is test-driven development (russ, 2026-12-22: "Yes to your guess, also TDD.").
who: [everyone]
applies_when: You found a bug or are about to fix one.
section: design-test-first
order: 10
layout: block
title: Test-first
index: tests
index_order: 20
index_with: test-first
---

Every bug found (by audit, review or test failure) gets a regression test first,
shown to fail on the unfixed code, then the fix; where the bug cannot be
reproduced deterministically, write the closest honest test and state its
limits. The one review checks this; no check does.

<!-- background -->

Every bug found (by audits, review or test failures) gets a regression
test first, shown to fail on the unfixed code, then the fix (amendment 19).
Where a bug cannot be reproduced deterministically (coroutine-only
interleavings, a real power loss), the closest honest test is written and
its limits are stated.
