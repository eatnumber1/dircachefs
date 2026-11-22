# F1080 queue fix verification

Scope: append-only continuation of `f1080-queue` from `0ebb7d60c`.
Author: GPT-6.1 Sol, OpenAI. No push or deployment was performed.
Delegated: none; this writing worker retained the lane-local fix work.

## Outcomes

- F1: an attributed construction refusal removes only its named member,
  writes a receipt and publishes `needs-fix`. The real-repository conflict
  case lands the good prefix and tail. A valid targetless batch diagnostic
  permits splitting; a targetless singleton remains unblamed.
- F2: targetless invalidation receipts permit fresh admission of the same
  cleaned reviewed commit. Attributed terminal refusals remain terminal.
- F3: batch construction uses reserved trusted `lanes/lane-200`; the README
  and design note name its production absolute path.
- F4/S19: historical captures, including `queue-fix-red.log` over
  `772573549`, are committed beneath the design note's captures directory.
  Historical bodies are unchanged; absent original headers are not invented.
- F6: real repositories and actual review records replace BatchTablesTest's
  seven mocked internals. Separate mutations removing source-object exposure
  and using the integration parent's review table both fail their cases.
- F7: both histories are bounded; receipt pruning is serialized across
  admission and runner writers. Paired dashboard evidence is pruned too.
- F8/S17/S18: documentation states singleton checkout side effects, removes
  stale status narration, and describes the queue rather than under-lock
  regating.
- S2/S5: commits are appended by change; earlier commits, including red
  tests-only commits and their original trailers, are unchanged.
- S4: replacement assertions require only the final snapshot at both merge
  gates after repeated main moves, explicit invalidation diagnostics, exact
  review output, source/integrated trailers and both carried review roles.
  Existing cannot-carry assertions retain their review-step refusal.
- S6-S9/S14-S16: transition helpers replace deeply nested orchestration;
  split progress is asserted; the unused directory argument is gone;
  premerge is imported directly; receipt/base helpers have docstrings;
  failure evidence survives an unavailable author directory; git executes
  outside dashboard transactions, with identity-checked observations.
- S10-S13: the reported continuation and dictionary alignments are fixed.

## Validation

Captures are in `merge-queue-design-2026-11-21/captures/`, relative to this
directory. Runtime red/green pairs cover readmission, conflicts, history
bounds, numbered workspace selection, targetless splits, dashboard lock
exclusion, missing author directories and receipt writer exclusion.
Mutation red/green pairs cover the real batch gates and author-log fallback.
Refactors preserve the existing green behavior rather than inventing reds.

- `f1080-fix-final-targets.log`: land, merge_lane, premerge, repo_shape and
  commit_subjects all pass; two targets execute and three are cached.
- `f1080-fix-final-tools.log`: `--config=fast //tools/...` passes all 185
  targets; 13 execute and the rest are cached.
- `f1080-fix-final-models.log`: both queue configurations, five known-bug
  controls and three reachability witnesses pass, all cached.
- `f1080-round-all-tools.log`: an earlier broad run failed
  `bash_guard_adversary_test` because its existing two-second deadline fired
  on the very-long-word case. `f1080-guard-isolated.log` passes in isolation.
  This non-reproduced guard incident is **not cleared by the rerun**; no
  guard observability change is included in this queue-only fix.

The alternative to targeted construction ejection was preserving a queue
head that permanently blocks unrelated authors. The alternative to bounded
history was lifetime growth under the dashboard lock. Expired receipts no
longer guarantee resumability; fresh ancestor/review admission is required.
The alternative to real gate tests was asserting internal call spelling,
which does not establish the properties against real git objects/tables.

## Coder checklist

Answers apply to this fix round, not inherited commits.

1. **Yes for behavior fixes.** Runtime red precedes each behavior fix.
   Behavior-preserving refactors use existing tests; strengthened gate and
   fallback tests also have failing mutation controls. These kernel/root-free
   tool checks use the existing host-static Bazel fixtures, not QEMU.
2. **Yes.** Existing git, Bazel and dashboard/premerge APIs are reused; no
   new dependency or tool API was introduced.
3. **Yes.** Membership, commit identity and target attribution are exact.
4. **Yes.** No timer, sleep or infrastructure retry loop was added. Reject
   strictly shrinks its next tested prefix; the transition asserts it.
5. **Yes.** Model actions and test symbols back the changed guarantees.
6. **Corrected in the follow-on review.** The independent history-size
   number had no supported source. Retention now derives from the maximum
   completed batch, as described in the design note; batch size remains
   the model's bound.
7. **Yes.** New paths have explicit dirty, conflict, targetless, missing-log,
   unavailable-log or writer-contention inputs; obsolete mock tests and
   stale queue documentation are removed.
8. **No problematic duplication.** The runner uses existing gates and
   JSON/lock helpers; no checked-in operation depends on scratch scripts.
9. **Not applicable.** No C++ or Abseil-covered helper was written.
10. **No coverage measurement.** Host-static regression and error-path tests
    pass; no guest coverage percentage was collected. Baselines are unchanged.
11. **Yes, with the guard incident retained above.** The final full fast
    tools invocation passes; this does not clear the earlier transient.
12. **No, history-waiver bookkeeping is incomplete.** New subjects and
    Co-Authored-By trailers identify F1080 and GPT-6.1 Sol at OpenAI. Reds are
    cited where behavior changes; refactors state their exemption. However,
    `1d37bbc68` deletes the replaced mock cases without a Weakens trailer;
    `a103c00f8` replaces the old global no-command assertion without one.
    This report records why the replacement tests preserve the refused
    member's protection, but cannot amend those commits under the explicit
    no-rewrite instruction. Foreman disposition is required before landing.
13. **Yes.** Results distinguish execution/cache, runtime reds/mutation reds,
    and coverage not measured. Alternatives and limitations are explicit.

No assertion of production outage recovery or fleet throughput is made.
