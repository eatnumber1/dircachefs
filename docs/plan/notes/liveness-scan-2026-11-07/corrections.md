# Corrections to the edge-triggered report's commits (F628)

These commit bodies contain false or missing statements. The commits
stand (a commit under review is not rewritten); this note says what each
holds. The captures are in `captures/`: `red-91373f5d7.log` and
`red-0d692e55f.log` are the failing runs of the two tests-only commits,
`green-tip.log` is the one passing run, of the scan's test and the model's
four TLC runs (none cached: a known-bug control passes by reaching its
expected violation):

```capture=docs/plan/notes/liveness-scan-2026-11-07/captures/green-tip.log
//formal:known_bug_liveness_scan_endKeepsReported_test                   PASSED in 4.6s
//formal:known_bug_liveness_scan_endOnOneAbsence_test                    PASSED in 3.8s
//formal:known_bug_liveness_scan_observeBeforeLock_test                  PASSED in 3.7s
//formal:liveness_scan_test                                              PASSED in 4.4s
//tools/agents:liveness_scan_test                                        PASSED in 1.2s
```

The headers of `red-91373f5d7.log` and `red-0d692e55f.log` were written
after those runs; their load was not recorded.

- **14e3b341d** (the model) cites `.review/edge-tlc.log`, which is not in
  the tree; the TLC runs are in `captures/green-tip.log`. The model then
  had two controls; the `endKeepsReported` control came with 68cfe30fb.
- **91373f5d7** (red tests) cites `.review/edge-red.log`, outside the
  tree, and says "7 failures, 2 errors": the run at that commit has 6
  failures and 1 error (`captures/red-91373f5d7.log`). It also
  says the tests include "an old deferral is P3 and one named in the stall
  notice is not": they do not. Row F983 already made a deferred
  coordinator never P3, so the commit has no stall-notice test. It
  renames the fixture's loop variable `path` back to `name`, which
  f385acc70 had renamed. It renames and rewrites
  `test_a_changed_fingerprint_starts_again`, which asked that a changed
  fingerprint be reported again, in place as
  `test_a_changed_fingerprint_is_the_same_state`, which asks the opposite
  (nothing is reported while a state lasts). It has no Weakens trailer for that.
  It adds `test_a_deferral_is_a_wait_however_old_the_unread`, a copy of a
  test the base already had; 0d692e55f deletes it again.
- **f385acc70** (plumbing) adds a `stalled` parameter that nothing reads;
  ac0338fd2 removes it.
- **ac0338fd2** (the fix) says "the grace period, the age fields and the
  `now` parameter are gone": the base had no grace period or age fields
  (F983 removed them) and ignored `now`; only `now` went. It has no
  "Failing first" heading: the failing run of its behaviour is
  `captures/red-91373f5d7.log`. It deletes
  `test_a_cleared_state_makes_the_next_occurrence_new` (one absence clears
  the entry); it renames and rewrites that test in place as
  `test_a_state_ends_at_the_second_absence_and_the_next_is_new`: a flap of
  one scan is no longer checked to clear the entry. It also strips
  `later` and `now=later` from
  `test_a_deferral_whose_sweep_tries_it_sends_no_notice`;
  `os.utime`, `later` and `now=later` from the old-unread test; and
  `now=10**9` from `test_a_deferral_is_a_wait_however_old_the_unread` (the
  scan has no clock any more): none checks any longer that an old
  deferral stays silent. It has no Weakens trailer for these either. The
  covering test is
  `test_a_deferred_coordinator_is_not_undelivered`: a deferred coordinator
  with unread work is not P3, which with no clock holds at every age.
- **0d692e55f** (red tests of the review) cites `.review/edge-red2.log`,
  outside the tree; `captures/red-0d692e55f.log` is the committed copy.
  It has no Weakens trailer; it deletes
  `test_a_deferral_with_an_old_unread_is_not_undelivered` (a base test: a
  deferral with two unread six hours old is not P3) and
  `test_a_deferral_is_a_wait_however_old_the_unread` (added by 91373f5d7);
  neither checks any longer that an old deferral stays silent (the age
  dimension left with `now`; whether a trailer was owed is Main's to
  judge). The covering test is
  `test_a_deferred_coordinator_is_not_undelivered`. It renames
  `test_reported_once_per_fingerprint` to `test_reported_once_per_state`;
  the assertions are unchanged.
- **68cfe30fb** (the fix of the review) also cites `.review/edge-red2.log`,
  outside the tree. It changes `confirm` to return four values while
  `DedupTest` still unpacks three, so the scan's tests fail at that commit;
  cf5a6cd5d completes it.
- The subjects `agents: liveness scan: ...` of the earlier commits belong
  to row F628 (the failure-detection effort); the later commits say
  `agents: F628: ...`.
- **The commit after 3bacb48a5** (red test of scan's return value) cites
  `.review/edge-red5.log`, outside the tree; `captures/red-scan-return.log`
  is the committed copy.
