# F1080 queue: verification

What the queue's tests and checks establish, as the tree stands. Captures
are in `merge-queue-design-2026-11-21/captures/`, relative to this
directory. Each capture has a header of command, cwd, code (the commit it
ran on, in this branch), exit and date, and "Runs" below says what each
shows.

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
| 1 | a defect of the tree | Reject the member | `tools/agents/merge_lane_test.py:CheckTest.test_a_defect_of_the_tree_keeps_status_one` |
| 3 | no answer: a dirty main checkout, an unreadable input, a red main, untracked files in the way, a gate source that is not main's | fails the step, blames nobody | `tools/agents/merge_lane_test.py:CheckTest.test_a_dirty_main_checkout_is_no_answer_not_a_defect`, `tools/agents/merge_lane_test.py:MainTest.test_a_missing_or_unreadable_batch_record_is_no_answer`, `tools/agents/merge_lane_test.py:CheckTest.test_a_global_input_is_reported_while_a_target_is_red`, `tools/agents/merge_lane_test.py:CheckTest.test_a_nested_repository_the_branch_adds_a_file_in_is_reported`, `tools/agents/merge_lane_test.py:CheckTest.test_a_file_above_an_untracked_one_has_one_reason`, `tools/agents/merge_lane_test.py:RedMainCliTest.test_a_merge_reads_the_graph_the_build_gave_it`, `tools/agents/merge_lane_test.py:GateSourceTest.test_a_main_without_the_source_is_no_answer`, `tools/agents/merge_lane_test.py:GateSourceTest.test_a_running_source_that_cannot_be_read_is_no_answer`, `tools/agents/merge_lane_test.py:GateSourceTest.test_a_missing_main_ref_is_no_answer` |
| 4 | a queued member drifted after its batch was built | Invalidate | `tools/agents/merge_lane_test.py:BatchGateTest.test_a_renamed_member_branch_is_drift_not_a_defect`, `tools/agents/merge_lane_test.py:BatchGateTest.test_a_missing_batch_branch_in_the_repo_is_drift`, `tools/agents/merge_lane_test.py:BatchGateTest.test_changed_base_or_dirty_member_refuses_before_main_moves`, `tools/agents/land_test.py:LandTest.test_member_drift_in_a_check_invalidates_never_rejects` |

## Runs

Every test run is uncached (`--nocache_test_results`); each capture ran the
command in its header.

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
- `f1080-gate-defect-red.log`, `f1080-exit-statuses-red.log` and
  `f1080-ejected-receipt-red.log`: for each of the three commits that change
  production and tests together, that commit's test files placed over the
  production files of its parent (the header names the parent as `code:` and
  gives the tree of the overlay), then `land_test` and `merge_lane_test`
  (and, for the first, `premerge_test` and `review_verdict_test`).
  - The gate-defect run fails `land_test`
    (`test_member_drift_in_a_check_invalidates_never_rejects`,
    `test_a_check_refusal_of_a_batch_splits_and_ejects_its_culprit`, and
    four more) and `merge_lane_test`
    (`PinnedGuidesTest.test_a_defect_of_the_tree_keeps_status_one`,
    `PinnedGuidesTest.test_a_dirty_main_checkout_is_no_answer_not_a_defect`
    and twelve more; both tests are in `CheckTest` from the commit that
    asserts drift for a dirty member). `LandTest.test_a_check_with_no_answer_never_ejects_a_member`
    passes there: it pins what status 3 keeps and shows no red.
  - The exit-statuses run fails `merge_lane_test`
    (`BatchGateTest.test_a_missing_batch_branch_in_the_repo_is_drift`,
    `MainTest.test_a_missing_or_unreadable_batch_record_is_no_answer` and
    two more) and errors
    `BatchGateTest.test_a_renamed_member_branch_is_drift_not_a_defect`.
  - The ejected-receipt run fails `land_test`
    (`test_an_ejected_commit_with_an_expired_receipt_is_not_reported_queued`
    and `test_shrink_refuses_a_test_in_flight`).
- `f1080-dirty-member-mutation-red.log`: with the dirty-member raise of the
  batch gate turned into a plain Refusal, `merge_lane_test` errors in
  `BatchGateTest.test_changed_base_or_dirty_member_refuses_before_main_moves`.
- `f1080-tip-green.log`: `//tools/...` at the commit named in its header, the
  last commit that changes code; every test passes,
  `land_test` and `merge_lane_test` among them.
  The first retake went red on one test only, `foreman_wait_test`:
  `WaitTest.AWaitStartedBeforeTheOwnerPidFileExistsFollowsTheOwner`
  (an inotify wait), a file outside this branch; it then passed 20 of 20
  with no change, and the capture is the green run after it. The flake is
  row F1221 (a test that fails once under load is fixed, not rerun).
- `f1080-history-gates.log`: `test_first_tool` and `weakens_tool` over the
  whole branch, from its first commit to the commit named in its header. They
  are `bazel run` commands, not test runs, so they are not uncached runs.
  `test_first_tool` judges the range from the first tests-only commit
  as one unit, so it is no red evidence for tests that later fix commits add;
  the captures above are.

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
