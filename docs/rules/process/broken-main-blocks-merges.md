---
id: rule-broken-main-blocks-merges
kind: local
mechanized: [//tools:history_gate_test]
audience: [orchestrator]
strength: rule
purpose: Whether a failure matters is decided by the build graph, not by eye (russ, 2026-10-24: "Don't eyeball the test failures.").
who: [everyone]
applies_when: A test is red on main, or you are about to land.
section: broken-main-blocks-merges
order: 30
layout: block
title: Broken main blocks merges
index: process
index_order: 96
index_text: Main moves only over a range whose affected tests, the readers of its files through the test graph, pass at the tip (russ, 2026-10-24: "Don't eyeball the test failures. Rule: If the main branch is broken, merges block on it getting fixed."; amended 2026-10-27).
---

- An agent must not land an ungated range.
- The history gate must run each affected test.
- The history gate must not run a large test.
- When a test fails on main, an agent must first fix the test.

<!-- background -->

Main moves only over a range whose affected tests pass at its tip. A test
is affected by a change when it reads one of the change's files through the
test graph (`bazel query rdeps` from the files, which `//tools:test_graph`
holds), a docs change included (russ, 2026-11-01: "docs are code"). The
history gate (`//tools:history_gate`) runs them and records the pass, and
the guard on main (`tools/githooks/reference-transaction`) refuses a
fast-forward over a range with no record.

russ, 2026-10-24: "Don't eyeball the test failures. Rule: If the main
branch is broken, merges block on it getting fixed." Amended 2026-10-27
(russ: "Yes. Amendment approved."): a red test on `main` blocks the merges
that can change its outcome, and no others, because the build graph decides
"provably unrelated", not judgement.

Large and enormous tests run in CI, not at the merge (russ, 2026-10-29:
"Don't run large tests at every merge"), except the ones a step's own
evidence needs ([test first](/docs/rules/style/test-first.md)).
