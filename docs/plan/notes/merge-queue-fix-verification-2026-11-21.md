# F1080 queue fix verification

Scope: continuation of `f1080-queue` from `0ebb7d60c`, with the subsequent
task's explicit authorization to repair fix-round commit history.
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
- S2/S5: commits through `0ebb7d60c`, including inherited red tests-only
  commits and original model/provider trailers, are unchanged. The follow-on
  history repair splits the first mixed fix commit and adds missing waivers;
  it preserves the pre-rebase final tree byte-for-byte.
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
12. **Yes after the authorized follow-on history repair.** Subjects and
    Co-Authored-By trailers identify F1080 and GPT-6.1 Sol at OpenAI. The first
    mixed fix commit is split and the test substitutions carry required
    Weakens trailers. Both history gates accept; the disposition below names
    the affected commits and replacement assertions.
13. **Yes.** Results distinguish execution/cache, runtime reds/mutation reds,
    and coverage not measured. Alternatives and limitations are explicit.

No assertion of production outage recovery or fleet throughput is made.

## Follow-on review disposition

The follow-on task explicitly instructs: fix the history itself, including
splitting or reordering commits. That instruction authorizes the repair
that the original append-only task prohibited. No merge or push is implied.

- Original `ca41c732a` is split into tests-only `1ffe675b9` and implementation
  `db7c29322`. The original red/green captures stay with implementation, not
  the first tests-only commit. No test assertion is changed by the split.
- Original `1d37bbc68` becomes `d78fb27cd`, carrying the required `Weakens:`
  explanation for replacing both mocked cases and using a granted non-Opus
  fixture reviewer. Real repository and mutation controls retain the intent.
- Original `a103c00f8` becomes `f89037e55`, with a `Weakens:` explanation for
  replacing the global no-command assertion with exact refused-member
  protection and permission for unrelated work to proceed.
- The newer fixture correction `7d3af54d5` also carries `Weakens:`: the real
  nontrivial rebase exits 1 on the injected index lock, not the test's guessed
  128. The no-op first member is no longer injected. Commit-id review input
  is corrected to the CLI's actual object-id contract.

`f1080-round2-test-first-history.log` and
`f1080-round2-weakens-history.log`, in the design note captures directory,
record acceptance of the repaired range beginning at `1ffe675b9`. The
waiver tool lists each deleted mock case and changed literal; those are
waived substitutions, not silently removed behavior protection.

The rebase failure path now checks unresolved index stages before treating
an error as a conflict. Index-lock failures preserve admissions; failures
aborting a conflict are infrastructure too. A construction refusal checks
the complete reviewed identity under the transaction before removing it or
marking its lane `needs-fix`. The interleaving case replaces a refused tip
with a newly reviewed one during integration and requires the latter to
land. The history cap is derived from the maximum completed batch, not an
unsupported independent number. Exact cases live in
`tools/agents/land_test.py:LandTest.test_rebase_index_lock_is_infrastructure_not_an_author_refusal`,
`tools/agents/land_test.py:LandTest.test_construction_refusal_does_not_evict_a_replacement_admission`,
`tools/agents/land_test.py:QueueStateTest.test_ejection_retention_is_derived_from_the_configured_batch_size`
and
`tools/agents/land_test.py:QueuePersistenceTest.test_receipts_retain_the_maximum_completed_batch`.

No Bazel command ran before the follow-on source edits, as that task
explicitly required. Its new tests precede implementation commits, but no
pre-edit red run is claimed. `f1080-round2-regressions.log` records the first
run's two fixture errors; `f1080-round2-fixtures.log` records their correction.
`f1080-round2-required-tests.log` records the five requested targets passing.

### Follow-on coder checklist

1. **No pre-edit red run:** the explicit latest instruction forbids Bazel
   before edits. Tests were committed first; the repaired history gate
   separately observes the first snapshot failing and the final passing.
   Host-static tool fixtures need neither guest root nor the kernel.
2. **Yes:** existing APIs and documented git rebase/ls-files operations.
3. **Yes:** conflict detection uses index stages; identity uses full records.
4. **Yes:** no timer, sleep or retry loop added.
5. **Yes:** model actions, git contract and regression symbols are cited.
6. **Yes:** no independent history-size number remains in production;
   completion retention derives from the configured model batch bound.
7. **Yes:** real conflict, real lock failure, concurrent replacement and
   completion-window inputs cover the changed decision paths.
8. **No duplication/scratch dependency:** existing transaction, git and
   receipt paths are reused. History repair uses git's rebase machinery.
9. **Not applicable:** no C++ or Abseil code.
10. **No guest coverage measurement:** host-static tests cover the changed
    paths; coverage baselines are unchanged. No percentage is claimed.
11. **Yes:** `f1080-round2-all-tools.log` records all 185 fast tools targets
    passing (12 executed, the rest cached). The prior guard incident remains
    separately recorded above; this round does not clear it by rerunning.
12. **Yes:** subjects use F1080, provider trailers identify OpenAI, test-only
    starts and required Weakens trailers satisfy the repaired history gates.
13. **Yes:** captures distinguish fixture errors, historical reds and final
    results; the history authorization and lack of coverage measurement are
    explicit. Delegated: none.

Final follow-on captures in the design note captures directory:

- `f1080-round2-final-test-first.log`: the repaired range beginning at
  `1ffe675b913aab272f5f42a2da6d0f9de0fd0521` is accepted.
- `f1080-round2-final-weakens.log`: the same range is accepted, with each
  substitution and its Weakens reason listed.
- `f1080-round2-required-tests.log`: the three touched agent targets,
  repo_shape and commit_subjects all pass.
- `f1080-round2-all-tools.log`: the full fast tools suite passes.
- `f1080-round2-models.log`: both configurations, five known-bug controls
  and three reachability witnesses pass, all cached.
