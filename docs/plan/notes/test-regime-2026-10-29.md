# Test regime: verify by content, bound the backlog (DRAFT)

Status: Enstated by russ, 2026-10-29 ("Ok. Let's enstate the plan. Go ahead"
/ "No I meant to include the test regime refinement"); slices dispatched in
order.

## Why

On 2026-10-29 three problems came up together.

- **The count deadlocked.** merge_lane refuses a code merge once 16 have
  landed since a large-tier pass (`MAX_UNVERIFIED`,
  `tools/agents/merge_lane.py:75`). It credits a pass only at a commit on main
  (`resolve_pass`, `:191-198`). A red on main could only be fixed by a merge,
  and that merge was refused.
- **The local "large tier" ran no large test.** The command merge_lane prints
  is `test.sh --config=fast --sizes=large,enormous`. But `--sizes` filters only
  on the `--shard` path (`.github/ci/test.sh:163-175`), and `fast` adds
  `--test_size_filters=small` (`.bazelrc:95`). Three runs executed 578 small
  tests and none of the 58 large or enormous ones not tagged `manual` or
  `xfstests` (`bazel query` at c7ce6619). Three passes were recorded
  on that evidence, and all three have been removed.
- **A fast test was missed before merge.** `//test/qemu:cov_objects_test` is
  small, and it reads `//tools/agents:BUILD.bazel`. The F207-w2 merge ran a
  hand-picked set (`//tools/...`, `//third_party/debian/...`) that didn't
  include it.

Large tests are slow, so they must not run per merge (russ). The count is a
proxy for the real intent: **main's code is verified by the large tests, and
when it isn't, the unverified part is small enough to find a bad change
cheaply.** The bisection bound is at most 4 large runs
(`docs/rules/process/bound-unverified-merges.md`).

## Requirements (russ, 2026-10-29)

1. Don't retest known-good code.
2. Don't depend on russ pushing on any schedule.
3. Use CI's results when russ has pushed.
4. Never block waiting for a push.
5. Don't run large tests at every merge.
6. Put a reasonable bound on how long main flies blind with no large-test
   result.

## The production path, end to end

Each slice below names the step it builds.

1. **Merge.** A lane runs `bazel test --config=presubmit //...` (small and
   medium, cached, no hand-picked targets) on the exact tree that main will
   fast-forward to. merge_lane lands it. There's no second run after merge,
   since it's the same tree.
2. **Fingerprint.** Each large test's fingerprint at a commit is Bazel's
   action key for that test: its binary, data, kernel, rootfs, toolchain and
   flags. That is Bazel's own definition of "the same test", and it's why the
   test cache is sound (`.github/ci/test.sh` header).
3. **Results ledger.** Each row is (test, fingerprint, result, source,
   duration, time). It's local, next to merge_lane's records in
   `~/.cache/dcfs-dashboard/`. A result applies to every tree with that
   fingerprint, wherever it was produced.
4. **Stale set.** The large tests whose fingerprint at main's tip has no
   recorded pass. Only these ever run (requirement 1). A merge that changes no
   large test's inputs (docs, records, unrelated code) adds nothing.
5. **CI import (requirements 2-4).** If russ pushed, CI's `full` job saves
   Bazel's per-target results as a workflow artifact. Today it already saves
   its profile and compact execution log. The verifier fetches them read-only
   with `gh run download`, as merge_lane already reads `gh run view`, and adds
   their rows. Nothing waits for CI; without a push the local verifier covers
   everything.
6. **Verifier.** A reviewed tool, started by the heartbeat and woken by
   merge_lane after each merge, with no timer or polling. When the machine is
   free of foreground work (gates, bisection, lane builds), it runs one
   `bazel test --local_test_jobs=N` over the whole stale set at main's tip,
   after importing CI rows first. Pre-emption means stopping it. Finished tests
   are already cached and in the ledger, so a restart reruns only those that
   were in flight. N comes from the machine: cores, RAM and guest memory (for
   example, ASan stress guests take 1024 MiB). With nothing stale it idles and
   blocks nothing.
7. **Gate.** merge_lane refuses a code merge only if it would push some large
   test past the bound below, which means the verifier has fallen behind.
   Results attach to fingerprints, not commits, so a fix whose tests passed at
   its own tree carries those passes with it, and the 2026-10-29 deadlock
   can't recur.
8. **Bisect.** A large test turns red. The ledger holds its last passing
   fingerprint and the merges that changed it, at most maximum unverified
   changes of them, so bisection needs at most log2(maximum unverified changes)
   runs of that one test, not the tier.

## The bound (requirement 6)

Exposure is per large test, at main's tip:

- **Changes:** the number of merges that changed its fingerprint since it
  went stale. Unrelated merges don't count.

Bound: no test stays stale across more than **maximum unverified changes**
fingerprint-changing merges. Starting value:

- **Maximum unverified changes = 16,** the current bisection bound.

## Smaller units: fewer slow tests

- **Split the suites by case.** pjdfstest, SibylFS, xfstests and the fault and
  stress campaigns contain fast and slow cases (russ). Split them into per-case,
  or per small group, targets, so each gets its own fingerprint and its own
  measured runtime.
- **Size follows measurement.** The ledger has each test's real runtime. A
  check flags a declared size that doesn't match the measured band. Fast cases
  move to small or medium, into the pre-merge tier. Only slow ones stay large.
- **Boot isn't the cost.** In the 2026-10-29 run, 552 of 578 tests took under
  10 s, guest tests among them. `rename_test` took 19.0 s, and the slowest
  test of all, `//test/qemu:mount_dcfs_test`, took 77.0 s
  (`lane-14/.review/large-tier3/run.log`, the small-only run at b89ee5d7).

## Hermeticity check (russ: a mismatch is "maybe something fixable")

**Assumption:** CI's and local action keys are equal for the same test at the
same commit.

**Check:** compare the two compact execution logs input by input on the
first push.

**If they differ:** that's a hermeticity bug (an absolute path, an
environment variable, a host tool, different flags). Diagnose it and fix it.
There's no fallback fingerprint.

## Formal model (first, per the formal-model rule)

One model of every merge gate together: test first (`formal/gate.tla`), red
main (`formal/mergegate.tla`), the bound (`formal/mergebound.tla`), the
ledger, the verifier, CI rows, crashes and pre-emption. Each gate is modeled
alone today, and both deadlocks (F246/F247 and 2026-10-29) came from how they
combine.

- **Safety:**
  - a pass is credited only for its own fingerprint;
  - the bound holds unless the gate refuses.
- **Liveness:**
  - a change that makes main verified can always land;
  - every stale test is eventually verified while the verifier has capacity.
- **Known bugs:** both deadlocks, kept as counterexamples.
- **Trace:** a spec checked against merge_lane's and the verifier's real
  decisions.

## Slices, in order (each test first)

0. Already in progress:
   - the false pass records removed;
   - merge_lane's refusal text fixed (red: its command, under `--list`,
     includes a large test);
   - F277 re-scoped to `--config=presubmit //...` in the lane (red: a change
     to `tools/agents/BUILD.bazel` reruns `cov_objects_test`).
1. The combined model and its trace spec.
2. Fingerprints and the ledger (path steps 2-4).
3. The CI artifact and its import (step 5), plus the hermeticity check.
4. The verifier (step 6), with N measured.
5. The gate change (step 7). Until it lands, the current count stays, so
   nothing is weaker in between.
6. In parallel: split the suites, and the size-versus-measured check.

## Open questions

- What N does the machine sustain? Measure on the first sweep.
- Does any test fail only under parallel load? Per the load-agnostic rule,
  that's a test bug to fix, not a reason to serialize.
- Medium tests in the pre-merge tier: is presubmit (small and medium) fast
  enough per merge, given the cache? Measure.
- Are CI's per-target results enough, or should CI also record the
  fingerprints it saw? It does, through the execution log.

## Revision 1 (2026-10-30)

- The gate rule is being designed as the combined merge-gate model first.
  Its environment comes from incident history, with three gate variants, the
  intent's liveness properties, the known-bug scenarios, and the culprit
  pipeline included. The rest of the earlier revision is superseded until the
  model reports.
- The maximum stale age is removed (russ, 2026-10-30: "I agree with removing
  the stale age entirely"). The stale set comes from Bazel's
  `--check_tests_up_to_date`.
- The bound's K is renamed "maximum unverified changes" throughout, and D is
  removed wherever it appeared (russ, 2026-10-30: "Use descriptive names").
