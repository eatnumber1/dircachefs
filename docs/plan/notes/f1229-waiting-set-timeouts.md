# F1229: six waiting-set cells near their short timeout

The land of `f1100-cost-by-pool` failed twice at presubmit on
`//formal:admission_waiting_set_turns_exempt_test`. The second attempt's land
log, `.review/land-queue-failure.log` in lane 174, is copied verbatim as
`captures/cost_by_pool_presubmit.log`; the first attempt's log was at the same
path and the second overwrote it. It is land's own log, not a `teecap.sh`
capture, so it has no header and this note cites it rather than quoting it:
Bazel reports the cell `TIMEOUT in 60.2s`, and TLC's last progress line
before the timeout reports 204 distinct states of the cell's 7688.

## The measurement

`captures/short_cells_measure.log` is one uncached run of the 28 waiting-set
targets declared with timeout `"short"` (60 s), at b41ac30b0 on main, with
`--local_test_jobs=1`, so Bazel ran one test at a time, and with
`--test_timeout=900`, which overrides the declared 60 s, so the run was not
under a 60 s limit: its header records the whole command. All 28 pass, and six
take 10 s or more; `formal/tlc_measured.tsv` records each of the six from this
run. The capture has no load line: `.review/teecap.sh` records the command,
the commit, the exit status and the date, not the host's load, and no reading
was saved, so no load was recorded for the run. "One test at a time" means
one within this Bazel run and says nothing of the host. The rows' seconds are
a run's, not a bound: the timeout above them is a hang guard
(`docs/rules/style/load-agnostic-tests.md`).

## The change

The test came first: `TlcTimeoutBudgetTest`'s
`test_the_slow_short_waiting_set_cells_are_measured` names the six rows,
and failed at e59c51c5f, before they existed (`captures/red.log`):

```capture=docs/plan/notes/f1229-waiting-set-timeouts/captures/red.log
AssertionError: {'adm[29 chars]st': (3260, 30.4, 1), 'known_bug_admission_wai[282 chars], 1)} != {'adm[29 chars]st': None, 'known_bug_admission_waiting_set_qu[217 chars]None}
```

The next commit, c8f5594cf, adds the rows and gives the six cells one worker
and timeout `"moderate"`, the minimum timeout for a measured cell
(`formal/dcfs_modules_test.py:MINIMUM_TIMEOUT`), above each recorded run,
which `test_each_measured_target_has_room_and_workers` requires of a recorded
cell, and the Bazel size `"medium"` that goes with it; the models and their
state spaces are unchanged. `captures/green.log` runs the module test and the
six cells uncached there, under their declared timeouts, and all pass:

```capture=docs/plan/notes/f1229-waiting-set-timeouts/captures/green.log
Executed 7 out of 7 tests: 7 tests pass.
```
