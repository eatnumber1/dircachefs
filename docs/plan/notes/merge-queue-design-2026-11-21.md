# Merge queue: exact-tree batching

## Intent and status

F1080 replaces one presubmit per waiting branch with one presubmit of a
batch integrated onto main. A passing batch must land **exactly** the tree
tested; rebasing a pass onto a newer main is not an optimization. The model
is `formal/merge_queue.tla`, with its scope and controls described in
`formal/README-merge_queue.md`.

This branch currently provides the pure state and dashboard transaction
primitives, not the batch runner. `tools/agents/land.py:land` still uses the
existing per-branch protocol. The outage is not resolved by these primitives.
The production path below is the integration design, not a deployment claim.

## Production path and existing gates

1. Admission runs land's ancestor and review steps, including clean checkout,
   followup-number and retained-findings checks, review verdicts and backed
   trailers. After `tools/agents/land.py:run_review` rewrites trailers, capture
   the resulting
   immutable commit, lane and branch. `Enqueue` appends that identity once.
2. One runner snapshots the FIFO head and main's exact commit. In a scratch
   checkout under its lane's `.review/`, it integrates each captured member
   onto the preceding member, preserving linear history. The author checkouts
   are not the batch workspace. A conflict identifies the member that cannot
   apply; it must not eject the whole batch.
3. Carry each member's verdicts to its integrated commit, then check each
   member's review against its own integration parent. Run the presubmit once
   on the final combined tree, outside the land lock, using main's gate.
4. Under the land lock, fetch main again, verify the base and all captured
   member identities, and run every merge refusal. Fast-forward main to the
   exact tested tip with `git merge --ff-only`. Remove the tested prefix only
   after success; never reconstruct or rebase it after its pass.
5. A failed batch tests the head half next. A failing singleton returns to its
   author with the actual failing target and log. A build/infrastructure error
   without a named failing target is not evidence for blaming a singleton.

Today's gates must remain authoritative: `tools/agents/land.py:run_ancestor`,
`tools/agents/land.py:run_review`, and `tools/agents/merge_lane.py:gates`,
including red-main refusal,
premerge evidence, commit subjects, clean main and repo shape. In particular,
`tools/agents/merge_lane.py:check_review` of the final tip alone cannot stand
in for review
of every batch member. The batch gate needs a checked chain of member ranges;
it must not turn off review or accept a fabricated aggregate verdict.

The alternative of calling today's merge once per member is insufficient:
only the combined tree passed, not every intermediate tree. The alternative
of reusing a pass after rebasing violates `formal/merge_queue.tla:LandsTested`.

## Model mapping

The source names the batch-test action `StartTest` and the split action
`Reject`; these are the batch test and split described in the brief.

| Model action | State primitive | Runner responsibility |
|---|---|---|
| `Enqueue` | `QueueState.enqueue` | Ancestor and review before admission |
| `StartTest` | `QueueState.start_test` | Build one tree from captured commits |
| `Finish` | A result supplied to `apply` | Capture actual Bazel completion and failing targets |
| `Apply`, `Land` | `QueueState.apply`, passing result | Gates and exact fast-forward before recording removal |
| `Apply`, `Reject` | `QueueState.apply`, failing result | Split, or return the named singleton failure |
| `Invalidate` | `QueueState.invalidate` | Observe changed base/member and discard the result |
| `Restart` | `QueueState.restart` | Exclusive runner ownership before forgetting abandoned work |

`tools/agents/land_test.py:QueueStateTest` pins FIFO order, split rounding,
singleton
ejection, restart and stale-result rejection. Matching includes base and
reviewed members, not just branch names. The tests target the model controls
`stalePass`, `noRetest`, `ejectBatch`, `noSplit` and `halfLandsWhole`.
They are not a
substitute for end-to-end batch gate tests or trace refinement.

## State and recovery

`tools/agents/land.py:queue_transaction` keeps `merge_queue.json` in
`DCFS_DASHBOARD_DIR`, beside `tools/agents/merge_lane.py:RED_RECORD`.
It uses `tools/agents/dashboard_lanes.py:lock` and
`tools/agents/premerge.py:write_json`, not a per-lane file. The record holds
the FIFO,
reviewed commit identities, split limit, current base/member snapshot and
singleton ejections with targets. Corrupt state refuses; it is not an empty
queue. `tools/agents/land_test.py:QueuePersistenceTest` checks round trips
and interrupted
transactions. Ordinary admission must not perform `Restart` on load.

`Invalidate` drops the current test only when its base or a tested member
changes. A changed waiting tail does not discard a valid current test.
Evicting a member of a split prefix resets the next batch to full size;
otherwise the split limit is retained. A changed tip cannot inherit admission
for its new
tip: it leaves the reviewed queue and needs review and admission again. This
is the concrete pinned-commit extension described in
`formal/README-merge_queue.md`, which fixes branches at enqueue time.

`Restart` forgets the current test and resets the next batch to full size,
retaining admissions. An abandoned Bazel process is not killed. The runner
must also reconcile a crash after main fast-forwarded but before queue
removal; the current pure state does not implement that reconciliation.

## Verdict carry and remaining integration

Reuse `tools/agents/review_verdict.py:rebased_entries`: it requires a passing
source review and equal `git patch-id --verbatim` deltas
(`tools/agents/review_verdict.py:same_patch_problem`). Supply the
preceding integrated member as the new base, so each proof covers that member's
own patch rather than the whole batch. The premerge record is different: it
belongs only to the final tested tree and is never carried by patch-id.

Before routing real lands through the queue, add failing-first integration
tests and implement batch construction, per-member gates, exclusive runner
ownership, failing-target capture, author notification, base/member checks at
apply, and crash-after-fast-forward reconciliation. Batch size and fill policy
still need the measurements F1080 requests; this slice adds no production
tuning setting or unmeasured default. No timers or polling are needed:
enqueue, runner completion and explicit restart are events.
