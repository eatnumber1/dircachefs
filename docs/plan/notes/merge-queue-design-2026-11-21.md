# Merge queue: exact-tree batching

## Intent

F1080 replaces one presubmit per waiting branch with one presubmit of a
batch integrated onto main. A passing batch must land **exactly** the tree
tested; rebasing a pass onto a newer main is not an optimization. The model
is `formal/merge_queue.tla`, with its scope and controls described in
`formal/README-merge_queue.md`.

## Production path and existing gates

1. Admission runs land's ancestor and review steps, including clean checkout,
   followup-number and retained-findings checks, review verdicts and backed
   trailers. After `tools/agents/land.py:run_review` rewrites trailers, capture
   the resulting immutable commit, lane and branch. `Enqueue` appends that
   identity once. A second invocation for that identity observes its receipt.
2. One runner snapshots the FIFO head and main's exact commit. In a scratch
   checkout at `/home/russ/Sources/dircachefs/lanes/lane-200`, the trusted
   numbered lane reserved for the queue (a standalone clone of origin with
   its own `.gate`, never a worktree of a draining lane), it integrates each
   captured member onto the preceding member, preserving linear history. The
   author checkouts are not the batch workspace. A singleton already on
   exactly that base uses its unchanged warm author checkout; its gate still
   checks the exact base.
   Its presubmit may write `.review/premerge_failure.json` and refresh the
   adjacent `.gate`, but never rewrites the reviewed source branch.
   Attributed construction refusals return only the offending member with a
   receipt and `needs-fix`; the remaining admissions continue in FIFO order
   (`tools/agents/land_test.py:LandTest.test_conflicting_member_returns_to_author_and_tail_still_lands`).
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
   `tools/agents/premerge.py:failed_targets` reads BEP TestSummary and
   TargetComplete failures, only for Bazel statuses 1 and 3; an uncovered
   diff names `//tools/diff_coverage:check`. A refusal of
   `merge_lane --check` (a gate defect) is a Reject too. `--batch-record` and
   `--batch-repo` give merge_lane the manifest and the batch tree.
   The diagnostic is pinned to the unchanged clean commit and tree. A stale,
   missing or malformed diagnostic is no answer, not an author ejection.

The existing gates remain authoritative: `tools/agents/land.py:run_ancestor`,
`tools/agents/land.py:run_review`, and `tools/agents/merge_lane.py:gates`,
including red-main refusal, premerge evidence, commit subjects, clean main
and repo shape. In particular,
`tools/agents/merge_lane.py:check_review` of the final tip alone cannot stand
in for review of every member. `tools/agents/merge_lane.py:check_batch_members`
checks the entire integration chain, each source ref and clean checkout,
each source and integrated review, patch identity and each red-main range.
The common gates then check combined-tree evidence and the whole merge.
`tools/agents/land.py:check_earlier_trailers` also checks each integrated
member range against its own parent. A trailer on an earlier commit still
needs a record of that integrated tree; batch integration does not relax
the existing refusal.

The alternative of calling merge once per member is insufficient:
only the combined tree passed, not every intermediate tree. The alternative
of reusing a pass after rebasing violates `formal/merge_queue.tla:LandsTested`.

## Captured test-first evidence

The sibling `merge-queue-design-2026-11-21/captures/` directory preserves
the `.review/f1080-*.log` files cited by this branch's append-only history.
Historical capture bodies are copied without changing their bytes; missing
historical command/date headers have not been invented after the fact.
The final verification captures include command, directory, completion date
and exit status headers, retaining Bazel's executed/cached target lines.

`captures/queue-fix-red.log` preserves the red run over `772573549` for the
tests added before `0ebb7d60c`: dirty/detached admission invalidation,
persistent batch workspace, completed receipts, review-table provenance,
lane object visibility and failed build-target attribution. It records
failures in all three touched agent targets, contradicting that later
commit body's statement that no red run was shown. This note supplies the
missing evidence without rewriting that commit or any tests-only commit.

## Model mapping

The source names the batch-test action `StartTest` and the split action
`Reject`; these are the batch test and split described in the brief.

| Model action | State primitive | Runner responsibility |
|---|---|---|
| `Enqueue` | `tools/agents/merge_queue.py:QueueState.enqueue` | Ancestor and review before admission |
| `StartTest` | `tools/agents/merge_queue.py:QueueState.start_test` | Build one tree from captured commits |
| `Finish` | A result supplied to `apply` | Capture actual Bazel completion and failing targets |
| `Apply`, `Land` | `tools/agents/merge_queue.py:QueueState.apply`, passing result | Gates and exact fast-forward before recording removal |
| `Apply`, `Reject` | `tools/agents/merge_queue.py:QueueState.apply`, failing result | Split, or return the named singleton failure |
| `Invalidate` | `tools/agents/merge_queue.py:QueueState.invalidate` | Observe changed base/member and discard the result |
| `Restart` | `tools/agents/merge_queue.py:QueueState.restart` | Exclusive runner ownership before forgetting abandoned work |

`tools/agents/land_test.py:QueueStateTest` pins FIFO order, split rounding,
singleton ejection, restart and stale-result rejection. Matching includes
base and reviewed members, not just branch names. The tests target the controls
`stalePass`, `noRetest`, `ejectBatch`, `noSplit` and `halfLandsWhole`.
`tools/agents/land_test.py:LandTest` also tests actual admission, linear batch
construction, one presubmit for multiple members, exact-tree fast-forward,
split isolation and restarts on either side of the fast-forward.
`tools/agents/merge_lane_test.py:BatchGateTest` uses real review and premerge
records, including second-member refusals. No production queue trace is
replayed through a Trace specification yet; the registry retains that gap.

## State and recovery

`tools/agents/land.py:queue_transaction` keeps `merge_queue.json` in
`DCFS_DASHBOARD_DIR`, beside `tools/agents/merge_lane.py:RED_RECORD`.
It uses `tools/agents/dashboard_lanes.py:lock` and
`tools/agents/premerge.py:write_json`, not a per-lane file. The record holds
the FIFO, reviewed commit identities, split limit, current base/member snapshot
and singleton ejections with targets. Corrupt state refuses; it is not an empty
queue. `tools/agents/land_test.py:QueuePersistenceTest` checks round trips
and interrupted transactions. Ordinary admission does not perform `Restart`
on load. A runner flock is held across batch processing, separate from the
land lock held only during validation and fast-forward. Admissions take
only the short dashboard lock and can append while another test is running.

`Invalidate` drops the current test only when its base or a tested member
changes. A changed waiting tail does not discard a valid current test.
Evicting a member of a split prefix resets the next batch to full size;
otherwise the split limit is retained. A changed tip cannot inherit admission
for its new tip: it leaves the reviewed queue and needs review and admission
again. A newly reviewed commit explicitly replaces its old admission. This
is the concrete pinned-commit extension described in
`formal/README-merge_queue.md`, which fixes branches at enqueue time.

`Restart` forgets the current test and resets the next batch to full size,
retaining admissions. An abandoned Bazel process is not killed. Before
fast-forward, the runner writes `merge_queue_landing.json` in the dashboard.
On restart it fetches main: if the journal's exact tested tip already landed,
it consumes only the recorded identities and writes their receipts without
retesting or merging, preserving newer admissions even if an author moved
after ff. Otherwise it discards the abandoned test and starts
again. Commit-keyed receipts live in the dashboard's `merge_queue_results/`.
An admitted author can resume without rebasing its frozen source first.

The completion window derives from the maximum members in a completed
`Apply`: `tools/agents/merge_queue.py:QueueState.start_test` caps that at
`batch_size`, as `formal/merge_queue.tla:StartTest` does. Retain that window
instead of choosing an independent history-size number. Production uses
`tools/agents/land.py:QUEUE_BATCH_SIZE`, from `formal/MC_merge_queue.cfg`;
the same bound covers the maximum identities in the pending-land journal.
Ejections are
trimmed on apply and reload; receipt writes prune old receipts and their
paired dashboard logs under a separate results lock. No code holding that
lock acquires the dashboard lock. Older invocations may need fresh admission
after receipt expiry; ancestor/review still refuse already-landed work.
The bound and write exclusion are pinned by
`tools/agents/land_test.py:QueueStateTest.test_ejection_history_is_bounded`,
`tools/agents/land_test.py:QueuePersistenceTest.test_receipt_storage_is_bounded`
and
`tools/agents/land_test.py:QueuePersistenceTest.test_receipt_writes_and_pruning_exclude_other_writers`.
The exact derivation is pinned by
`tools/agents/land_test.py:QueueStateTest.test_ejection_retention_is_derived_from_the_configured_batch_size`
and
`tools/agents/land_test.py:QueuePersistenceTest.test_receipts_retain_the_maximum_completed_batch`.

Singleton failure receipts name the branch, failing target and durable log
in the author's `.review/land-queue-failure.log`; dashboard lane state becomes
`needs-fix`. Later passing batches do not overwrite this log.

## Verdict carry and operating choices

Reuse `tools/agents/review_verdict.py:rebased_entries`: it requires a passing
source review and equal `git patch-id --verbatim` deltas
(`tools/agents/review_verdict.py:same_patch_problem`). Supply the
preceding integrated member as the new base, so each proof covers that member's
own patch rather than the whole batch. The premerge record is different: it
belongs only to the final tested tree and is never carried by patch-id.

`tools/agents/land.py:QUEUE_BATCH_SIZE` uses the batch size of three in
`formal/MC_merge_queue.cfg`. It is a fixed modelled bound, not a measured
throughput optimum or a new user setting. The runner immediately takes the
available head prefix; there is no fill timer. Main movement is observed at
the fetch after a test finishes, so a stale test completes before its result
is discarded. This avoids polling and never kills another run.

Infrastructure failures stop the runner without automatic retries; their
admissions remain for an explicit corrected invocation. A valid targetless
batch failure splits, but a singleton without a named target is not ejected
(`tools/agents/land_test.py:LandTest.test_targetless_test_failure_splits_before_stopping_at_singleton`).
Construction conflicts and unavailable verdict carry identify the refused
source rather than attributing a presubmit failure to another caller.
The model's flake and interaction limitations in
`formal/README-merge_queue.md` still apply.
