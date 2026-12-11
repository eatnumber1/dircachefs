---
id: rule-design-test-first
kind: local
mechanized: [//tools:history_gate_test, //tools:test_first_test]
audience: [author]
strength: rule
section: design-test-first
order: 10
layout: block
title: Test-first
index: tests
index_order: 20
index_with: test-first
---

Every bug found (by audits, review or test failures) gets a regression
test first, shown to fail on the unfixed code, then the fix (amendment 19).
Where a bug cannot be reproduced deterministically (coroutine-only
interleavings, a real power loss), the closest honest test is written and
its limits are stated.
