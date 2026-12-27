---
id: rule-broken-main-blocks-merges
kind: local
mechanized: [//tools:presubmit_test]
audience: [orchestrator]
strength: rule
purpose: Whether a failure matters is decided by the build graph, not by eye (russ, 2026-10-24: "Don't eyeball the test failures.").
who: [everyone]
applies_when: A test is red on main, or you are about to submit.
section: broken-main-blocks-merges
order: 30
layout: block
title: A broken main
index: process
index_order: 96
index_text: Main moves only over a range whose tests all pass at the tip (russ, 2026-10-24: "Don't eyeball the test failures. Rule: If the main branch is broken, merges block on it getting fixed."; every test, a cached pass included, since 2026-12-12).
---

- An agent must not submit an unverified range.
- The presubmit must run each test that does not carry the `manual` tag.
- When a test fails on main, an agent must first fix the test.

<!-- background -->

Main moves only over a range whose tests pass at its tip. A test
is affected by a change when it reads one of the change's files through the
test graph (`bazel query rdeps` from the files, which `//tools:test_graph`
holds), a docs change included (russ, 2026-11-01: "docs are code"). The
presubmit (`//tools:presubmit`) runs them and records the pass, and
the guard on main (`tools/githooks/reference-transaction`) refuses a
fast-forward over a range with no record, unless a fetch found it on
`origin/main`, where the merge queue put it after the same presubmit.

russ, 2026-10-24: "Don't eyeball the test failures. Rule: If the main
branch is broken, merges block on it getting fixed." Amended 2026-10-27
(russ: "Yes. Amendment approved."): a red test on `main` blocks the merges
that can change its outcome, and no others, because the build graph decides
"provably unrelated", not judgement.

Since 2026-12-12 the presubmit runs every test of the tree at the tip, not only
the affected ones, and a pass that Bazel serves from its cache counts
([how a range is submitted](/docs/rules/process/submitting.md)); the manual
tests stay out, but for those of `//:presubmit` (the models that take minutes
and the push set of the kernel variants), which the cache serves until a file of
theirs changes.
The large tests run too, unlike under the ruling of 2026-10-29 ("Don't run large
tests at every merge"), which is older: AFTER filters no size
(`tools/presubmit_main.cc`). Only the coverage stage leaves them out.
