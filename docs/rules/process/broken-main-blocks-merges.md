---
id: rule-broken-main-blocks-merges
kind: local
mechanized: [//tools/agents:merge_lane_test]
audience: [orchestrator]
strength: rule
section: broken-main-blocks-merges
order: 30
layout: block
title: Broken main blocks code merges
index: process
index_order: 96
index_text: A red test on main blocks every merge that can change that test's outcome — its affected tests by Bazel rdeps, or a change to a global build input (.bazelrc, MODULE.bazel, toolchains, .github/ CI config) — while other merges proceed (russ, 2026-10-24: "Don't eyeball the test failures. Rule: If the main branch is broken, merges block on it getting fixed."; amended 2026-10-27).
---

A code merge is blocked while any test it can affect is red on `main`,
except the fix itself. A test is affected by a change when
`bazel query rdeps` from the change's files reaches it. At merge, a
step's directly affected tests run even when they are size large (the
tests whose sources or direct deps the step changes); the slow guest
tiers stay excluded and are checked after merge by CI (russ, 2026-10-26:
"Yes I agree", to Main's proposal). Cause:
tools/agents:foreman_test is a host-only unit test sized large, so a
foreman.py change could merge without it running (found by foreman-4 on
25.193, 2026-10-26). Plan and
docs-only changes still land (russ, 2026-10-24: "No, only code changes.";
the scoping was agreed 2026-10-24 and is enforced by 25.173). While
`main` is broken the fix is the top priority: a step whose `test_first`
was rejected because `main` was red is replayed on the fixed `main` and
re-checked, never judged unrelated by eye (russ, 2026-10-24: "Don't
eyeball the test failures. Rule: If the main branch is broken, merges
block on it getting fixed."). The first case is F133 (25.170).
Amended 2026-10-27 (russ: "Yes. Amendment approved."): A red test on
`main` blocks every merge that can change that test's outcome. A merge
can change it when the test is among the merge's affected tests,
computed by Bazel rdeps from the changed files, or when the merge
changes global build inputs that Bazel's graph doesn't show:
`.bazelrc`, `MODULE.bazel`, toolchains, `.github/` CI config. Other
merges proceed, because they can't make the red test better or worse,
provided that the red test has an owner and a step to fix it, and the
merge's own affected tests pass. Fixing the red test stays top priority.
Why: the rule exists to stop changes piling onto a broken test or
hiding its cause; a merge provably outside the test's dependency
closure can do neither, and the build graph decides "provably", not
judgement. `merge_lane` enforces it (tools/agents/README.md, "The record
of red targets"), modelled in formal/mergegate.tla.
