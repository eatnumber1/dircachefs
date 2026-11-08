---
id: rule-broken-main-blocks-merges
kind: local
mechanized: [//tools/agents:merge_lane_test, //tools/agents:premerge_test, //tools/agents:premerge_set_test]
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

A merge is blocked while any test it can affect is red on `main`,
except the fix itself. A test is affected by a change when
`bazel query rdeps` from the change's files reaches it. At merge, a
step's directly affected tests run even when they are size large (the
tests whose sources or direct deps the step changes); the slow guest
tiers stay excluded and are checked after merge by CI (russ, 2026-10-26:
"Yes I agree", to Main's proposal). Cause:
tools/agents:foreman_test is a host-only unit test sized large, so a
foreman.py change could merge without it running (found by foreman-4 on
25.193, 2026-10-26). A docs merge is blocked only when the change reaches a
red target through the test graph (russ, 2026-10-24: "No, only code changes.",
superseded by russ's 2026-11-01
"[docs are code](/docs/rules/process/docs-are-code.md)"); every merge needs a passing
pre-merge record for its exact tree. While `main` is broken the fix is the
top priority: a step whose `test_first` was rejected because `main` was red
is replayed on the fixed `main` and re-checked, never judged unrelated by eye
(russ, 2026-10-24: "Don't eyeball the test failures. Rule: If the main branch
is broken, merges block on it getting fixed."). The first case is F133 (25.170).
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
that read it), which `merge_lane` requires. The tier is small and medium tests
only. It leaves the merge-time run of a step's directly affected tests,
described above in the sentence that starts "At merge", unchanged: those
still run at merge, large ones too. The large and enormous tiers run on every
push in CI and locally when idle; a failure gets an owner on the red list and
is fixed first.
