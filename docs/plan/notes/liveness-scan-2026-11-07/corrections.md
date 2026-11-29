# Corrections to the edge-triggered report's commits (F628)

The review of the edge (Hamming, msg 97) found false or missing statements
in the commit bodies. They stand (no rewrite after a review starts); this
note says what each commit contains. The captures are in `captures/`.

- **14e3b341d** (the model) cites `.review/edge-tlc.log`, which is not in
  the tree. The TLC runs of the model and its three controls are in
  `captures/tlc-*.log`. The model then had two controls; the
  `endKeepsReported` control came with the fix of the review.
- **91373f5d7** (red tests) says "7 failures, 2 errors": the run at that
  commit has 6 failures and 1 error (`captures/red-91373f5d7.log`). It also
  says the tests include "an old deferral is P3 and one named in the stall
  notice is not": they do not. Main's F983 already made a deferred
  coordinator never P3, so the commit has no stall-notice test. It
  renames the fixture's loop variable `path` back to `name` that f385acc70
  had renamed, a needless revert. It deletes
  `test_a_changed_fingerprint_starts_again`, which asked that a changed
  fingerprint be reported again; the new
  `test_a_changed_fingerprint_is_the_same_state` asks the opposite (Main's
  order: nothing while a state lasts). It has no Weakens trailer for that.
- **f385acc70** (plumbing) adds a `stalled` parameter that nothing reads;
  the fix commit removes it.
- **ac0338fd2** (the fix) says "the grace period, the age fields and the
  `now` parameter are gone": the base had no grace period or age fields
  (F983 removed them) and ignored `now`; only `now` went. It deletes
  `test_a_cleared_state_makes_the_next_occurrence_new` (one absence clears
  the entry); a test that the second absence ends a state replaces it, so
  a flap of one scan is no longer checked to clear the entry. Its own
  result: `captures/green-ac0338fd2.log` (liveness_scan_test passes); the
  failing run of the behaviour is the red commit's.
- All the subjects `agents: liveness scan: ...` belong to row F628 (the
  failure-detection effort); the commits of the review say
  `agents: F628: ...`.
