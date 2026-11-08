# The land lock: tests first (F722)

The evidence the review of 2026-11-07 asked for: the tests of
`tools/agents/land_test.py` fail on main's `land.py` and pass on the
branch's. Run as below (the agent configuration filters the test output
without the last flag):

```
python3 -I tools/agents/bazel_gate.py bazel test --config=fast \
  //tools/agents:land_test --test_output=errors --ui_event_filters=+info
```

## Main's land.py (`git show origin/main:tools/agents/land.py`)

```
ERROR: test_a_land_waits_for_the_land_before_it_and_says_so
ERROR: test_a_regate_runs_the_presubmit_again_under_the_lock
ERROR: test_the_hand_over_happens_before_the_lock_is_taken
ERROR: test_the_land_lock_is_held_from_the_check_to_the_merge
ERROR: test_the_land_lock_is_let_go_when_a_step_fails
FAIL: test_a_branch_behind_origin_main_is_rebased_at_step_1
FAIL: test_a_conflicting_move_is_refused_at_step_1_and_changes_nothing
FAIL: test_a_conflicting_regate_is_refused_and_changes_nothing
FAIL: test_a_move_whose_verdicts_cannot_be_carried_is_refused_at_step_1
FAIL: test_a_regate_whose_verdicts_cannot_be_carried_is_refused
FAIL: test_main_moving_again_after_the_regate_is_refused
FAIL: test_main_moving_during_the_presubmit_is_regated_once
Ran 61 tests in 33.310s
FAILED (failures=7, errors=5)
```

The errors are the tests that use `land.lock_path` and the `flock` argument,
which main's land does not have. Of the failures, three are the new step-1
behavior (a moved main is the regate, a conflict or an uncarried record is
refused with the tip kept) and four are the old regate tests, whose
expectations changed with the lock: the check no longer runs before the
regate (the fetch under the lock finds the move first), and "main moved
again" is step 4's refusal.

## The branch's land.py

```
Executed 1 out of 1 test: 1 test passes.
```

(61 tests, all passing; `//tools/...` passes with 169 tests.)

## What the tests do not show

- The hand-over's exec is faked (`HandedOver`), so the test shows only that
  the exec happens with the lock free (the lock is taken at step 4, after the
  hand-over). A real exec would close the lock's file (Python opens files
  close-on-exec, PEP 446), which does not matter while nothing execs under
  the lock.
- Step-2's trailer rewrite changes the message of the tip, so the refusals
  after step 2 compare the parent and the branch's identity with HEAD; the
  refusals of step 1 compare the exact tip (`assert_not_rebased`).

## Round 3 (the second deciding review's findings)

Tests first, run on the tip before the fix (3 failures of 65, the fourth new
test being a guard that passes on both):

```
FAIL: test_a_dirty_tree_under_the_lock_is_named_not_called_a_conflict
  'the tree is not clean' not found in 'land: step 5 (merge) failed: regate:
  rebase onto origin/main conflicted: error: cannot rebase: You have
  unstaged changes. ...; git rebase --abort failed too: ...'
FAIL: test_a_move_found_at_step_1_hands_over_before_the_rebase
  Lists differ: [5a08f496...] != [ea9a2401...]   (the rebase ran first)
FAIL: test_the_regate_under_the_lock_names_the_step_that_found_the_move
  'land: step 4 (check) failed: regate: rebase' not found in 'land: step 5
  (merge) failed: regate: rebase onto origin/main conflicted: ...'
```

After the fix: `//tools/agents:land_test` passes (65 tests).
`test_a_process_a_step_leaves_behind_does_not_keep_the_lock` is a guard
for the merge child (F587): it passes before and after.

## Round 4 (the second deciding review's should and nits)

Tests first; with the check and the truncation taken out, 2 of 67 fail:

```
FAIL: test_a_move_that_changed_main_s_land_is_refused_under_the_lock
  AssertionError: 0 != 1   (the land went on with the old copies)
FAIL: test_the_review_step_truncates_its_log
  "an earlier land's line" unexpectedly found in the log
```

With them, `//tools/...` passes (170 tests).

## Timings (2026-11-07, lane-9)

The figures land.py and the README cite, from the land runs of that day:
step 3 (presubmit) 647 s with the Bazel cache cold, 101.9 s warm; step 4
(check) 101 to 190 s; step 5 (merge) about 65 s.
