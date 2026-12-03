<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# Cheap checks before the slot (F632, open)

S2 (dc3b2db1, 2026-11-07) waited over an hour in the gate, ran the full
presubmit (1,168 tests green), and then failed `diff_coverage` on four
uncovered branches, so it needs another full presubmit (Main). A check that is
cheap and certain to fail must not cost a full claim.

The land design runs the checks that need no full presubmit before the land
takes its full claim: the diff-coverage of the branch's own tests
(`diff_coverage` on the affected tests alone, a small claim), then
`repo_shape` and the style checks. Only a branch that passes them queues for
the full claim, and a failure there costs one small claim. Whether coverage
over the affected tests equals coverage over the full run is the open
question; a gap makes the early check advisory (`land.py` still runs the full
one at step 4).

Main's addition of 2026-11-07 (F534): the tests a diff affects should run
before it asks for a slot; `foreman_test` is not in `--config=fast`, so a
change to `foreman_session` met its test only at the test-first gate run.
Affected-test selection (`bazel query` of the reverse dependencies of the
changed files, run as a small claim) is the way.
