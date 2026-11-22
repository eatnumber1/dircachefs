# F1080 queue: verification

What the queue's tests and checks establish, as the tree stands. Captures
are in `merge-queue-design-2026-11-21/captures/`, relative to this
directory. Each of the five has a header of command, cwd, code (the commit
it ran on, in this branch), exit and date: `f1080-defects-red.log`,
`f1080-main-state-red.log`, `f1080-hand-over-red.log`,
`f1080-tip-green.log` and `f1080-history-gates.log`; "Runs" below says what
each shows.

## Behaviour and its tests

- A construction refusal names one member. Only that member is removed,
  with a receipt, and the clean prefix before it lands first
  (`tools/agents/land_test.py:LandTest.test_a_refused_member_behind_a_clean_prefix_lets_it_land_first`).
- A targetless invalidation receipt lets the same cleaned reviewed commit
  be admitted again; an attributed refusal stays terminal
  (`tools/agents/land_test.py:LandTest.test_a_stale_failure_receipt_of_a_commit_not_ejected_does_not_block_it`).
- The batch tree is the reserved trusted lane `lanes/lane-200`
  (`tools/agents/land.py:QUEUE_TREE`), a standalone clone with its own gate.
- Receipts and the ejected history are bounded and pruned under one lock; an
  ejected commit whose receipt expired is still reported as ejected
  (`tools/agents/land_test.py:LandTest.test_an_ejected_commit_with_an_expired_receipt_is_not_reported_queued`).
- A queued member that changed, or whose branch moved, drifts; a refusal
  that gives no answer ejects nobody.

## `merge_lane --check` statuses and their tests

| Status | Meaning | land does | Test |
|---|---|---|---|
| 1 | a defect of the tree | Reject the member | `tools/agents/merge_lane_test.py:PinnedGuidesTest.test_a_defect_of_the_tree_keeps_status_one` |
| 3 | no answer: a dirty main checkout, an unreadable input, a red main, untracked files in the way, a gate source that is not main's | fails the step, blames nobody | `tools/agents/merge_lane_test.py:PinnedGuidesTest.test_a_dirty_main_checkout_is_no_answer_not_a_defect`, `tools/agents/merge_lane_test.py:MainTest.test_a_missing_or_unreadable_batch_record_is_no_answer`, `tools/agents/merge_lane_test.py:ReviewGateTest.test_review_verdict_is_a_gate_source` |
| 4 | a queued member drifted after its batch was built | Invalidate | `tools/agents/merge_lane_test.py:BatchGateTest.test_a_renamed_member_branch_is_drift_not_a_defect`, `tools/agents/merge_lane_test.py:BatchGateTest.test_a_missing_batch_branch_in_the_repo_is_drift`, `tools/agents/land_test.py:LandTest.test_member_drift_in_a_check_invalidates_never_rejects` |

## Runs

Every run is uncached (`--nocache_test_results`) and ran the command in its
header.

- `f1080-defects-red.log`: `land_test` and `merge_lane_test` over the
  tests-only commit that pins the queue defects, before their fixes.
  `land_test` fails; `merge_lane_test` passes, so the capture shows no red
  for the status 3 and 4 tests of `merge_lane_test`.
- `f1080-main-state-red.log`: the same two targets over the second tests-only
  commit of the status 3 fix, which pins a red main and a file in the way as
  status 3 and a second main move in step 1 as a step failure. Both fail.
- `f1080-hand-over-red.log`: the same two targets over the tests-only commit
  that pins the hand-over reason. `land_test` fails; `merge_lane_test`
  passes.
- `f1080-tip-green.log`: `//tools/...` at the commit named in its header,
  which is the last code change; every test passes, `land_test` and
  `merge_lane_test` among them.
- `f1080-history-gates.log`: `test_first_tool` and `weakens_tool` over the
  branch. The red-first evidence of the status 3 and 4 tests that no capture
  shows red is that run's ACCEPTED.

## Coder checklist

1. Test first: each behaviour fix follows a tests-only commit that is red on
   the parent; the tools are host-static, so they need neither root nor the
   kernel.
2. Existing git, Bazel and dashboard APIs are reused; no new dependency.
3. Membership, commit identity and target attribution are exact.
4. No timer, sleep or retry loop; Reject strictly shrinks its next prefix.
5. Model actions (`formal/merge_queue.tla`) and test symbols back the
   guarantees, as the table above and the design note's mapping show.
6. No history-size number lacks a source: the retention derives from the
   configured batch size.
7. New paths have dirty, conflict, targetless, missing-log and
   writer-contention inputs.
8. No duplicated machinery and no checked-in step that depends on a scratch
   script.
9. No C++ or Abseil-covered code.
10. No guest coverage was measured; baselines are unchanged.
11. The fast tools suite passes.
12. Subjects start with F1080 and trailers name the model and its provider.
13. The record states what was run, what was cached and what was not
    measured. Delegated: none.
