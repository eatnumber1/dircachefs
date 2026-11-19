---
id: rule-broken-main-blocks-merges
kind: local
mechanized: [//tools/agents:merge_lane_test, //tools/agents:merge_lane_unbounded_test, //tools/agents:premerge_test, //tools/agents:premerge_set_test]
audience: [orchestrator]
strength: rule
section: broken-main-blocks-merges
order: 30
layout: block
title: Broken main blocks merges
index: process
index_order: 96
index_text: A red test on main blocks every merge that can change that test's outcome — its affected tests by Bazel rdeps, or a change to a global build input (.bazelrc, MODULE.bazel, toolchains, .github/ CI config) — while other merges proceed (russ, 2026-10-24: "Don't eyeball the test failures. Rule: If the main branch is broken, merges block on it getting fixed."; amended 2026-10-27).
---

A merge is blocked while any test it can affect is red on `main`, except the
fix itself. A test is affected by a change when `bazel query rdeps` from the
change's files reaches it. The pre-merge presubmit (below) runs every small
and medium test, the step's affected ones among them. The large and enormous
tests a step reaches run in CI on every push (paused while F392 holds) and in
the nightly act run once F412's trial passes. The merge gate runs none of them
and requires no large-test result (russ, 2026-10-29, requirement 5 of the test
regime he enstated that day, as `docs/plan/notes/test-regime-2026-10-29.md`
records it: "Don't run large tests at every merge"; D1, `docs/plan/log.md`,
2026-10-30, foreman-5's entry: the large-tier merge bound is deleted, by
russ's order; `docs/rules/process/red-ci-until-ship.md`, russ, 2026-10-17:
"No. Until we ship, a red CI is not a problem."; its reading, the
Orchestrator's, is to propose no pre-push or pre-merge gate for the large
tiers). This does not stop a lane running a large test that its step's
evidence needs ([test first](/docs/rules/style/test-first.md)). Superseded in
its large-test part only, by Main's 2026-11-19 ruling
(`docs/plan/followups/F1122.tsv`): russ, 2026-10-26: "Yes I agree", to Main's
proposal that a step's directly affected tests run at merge even when sized
large. D1 deleted the large-tier merge bound and `tools/agents/large_tier.py`
(748efc5d8), the last merge-time gate on large tests. The incident was
`//tools/agents:foreman_test`, a host-only unit test then sized large, so a
foreman.py change could merge without it running (found by foreman-4 on
25.193, 2026-10-26); it is sized medium now (the comment at that target in
`tools/agents/BUILD.bazel`, citing
`docs/plan/notes/f304-sizing-2026-10-31.md`), so presubmit runs it.
A docs merge is blocked only when the change reaches a red target through the
test graph (russ, 2026-10-24: "No, only code changes.", superseded by russ's
2026-11-01 "[docs are code](/docs/rules/process/docs-are-code.md)"); every
merge needs a passing pre-merge record for its exact tree. While `main` is
broken the fix is the top priority: a step whose `test_first` was rejected
because `main` was red is replayed on the fixed `main` and re-checked, never
judged unrelated by eye (russ, 2026-10-24: "Don't eyeball the test failures.
Rule: If the main branch is broken, merges block on it getting fixed."). The
first case is F133 (25.170).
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

**The pre-merge tier** (F277; F297's exit plan, which russ approved on
2026-10-29: "Ok. Let's enstate the plan. Go ahead") is the full presubmit,
with no hand-picked targets: `bazel test --config=presubmit //...` in the lane
through `tools/agents/bazel_gate.py`, on the exact tree that main
fast-forwards to, so that nothing runs again after the merge. `bazel_gate.py`
writes a record for the tree when Bazel exits 0 on a clean tree, and
`merge_lane` refuses a merge without a passing record for the tip's tree
(every merge, docs included: russ, 2026-11-01:
"[docs are code](/docs/rules/process/docs-are-code.md)"). A hand-picked
set once missed `//test/qemu:cov_objects_test`, which reads
`//tools/agents:BUILD.bazel` (found at F207-w2); `premerge_set_test` keeps
that case. For a merge that changes C++ the record also holds the
diff-coverage part (F277c: CI's check on the lane's change, run on the tests
that read it), which `merge_lane` requires. The tier is small and medium
tests only. The large and enormous tiers run as the first paragraph says ("The
large and enormous tests a step reaches run in CI"); the merge gate runs none;
a failure gets an owner on the red list and is fixed first.
