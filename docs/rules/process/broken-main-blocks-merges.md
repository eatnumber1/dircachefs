---
id: rule-broken-main-blocks-merges
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: broken-main-blocks-merges
order: 30
layout: block
title: Broken main blocks code merges
index: process
index_order: 96
index_text: A code merge is blocked while any test it can affect is red on main, except the fix itself (russ, 2026-10-24: "Don't eyeball the test failures. Rule: If the main branch is broken, merges block on it getting fixed.").
---

A code merge is blocked while any test it can affect is red on `main`,
except the fix itself. A test is affected by a change when
`bazel query rdeps` from the change's files reaches it. Plan and
docs-only changes still land (russ, 2026-10-24: "No, only code changes.";
the scoping was agreed 2026-10-24 and is enforced by 25.173). While
`main` is broken the fix is the top priority: a step whose `test_first`
was rejected because `main` was red is replayed on the fixed `main` and
re-checked, never judged unrelated by eye (russ, 2026-10-24: "Don't
eyeball the test failures. Rule: If the main branch is broken, merges
block on it getting fixed."). The first case is F133 (25.170).
