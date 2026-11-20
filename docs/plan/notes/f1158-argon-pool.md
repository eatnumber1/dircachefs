# F1158: retire the separate Argon pool

## Decision and scope

Drop an Argon /usage row, including one in a saved panel; do not read it
as Gemini. F536's measurement (recorded in
`docs/plan/notes/argon-gemini-pool.md`) found no Argon row from
2026-11-05 and found an Argon call drawing Gemini's five-hour meter.
It establishes the new billing, not equivalence of the old meters.
F1155's `no_reading` described a pool no current route reaches; the seed
and example pool are now deleted. No local configuration was read or changed.

`tools/agents/dashboard_lanes.py:agy_pool` no longer maps the separate
group. `quota` keeps only names in `POOL_ORDER`, clearing a saved retired
row even if its reset is in the future. `ARGON_WEEK` is gone.

`tools/agents/quota_share.py:POOLS` loses the historical Argon column.
Its `pool_of` returns no pool for an Argon dispatch before 2026-11-05;
on or after that date (or without a date), it still returns Gemini.
Thus an October report has no Argon column or Argon weekly conversion,
and Gemini's October token denominator does not gain those tokens.
The jobs still exist in the ledger and cost data, with an `unpooled`
label. Run draws likewise omit older Argon runs, dated by their start.
This intentionally removes F1019's historical weekly attribution rather
than inventing a conversion between unrelated meters.

The price fixture now uses the existing agy Claude/GPT week for its
exhausted-pool cases. Legacy Argon names remain only as regression inputs
and in saved-state renderer fixtures: rendering an arbitrary old state
does not configure, parse or restore its pool. Foreman's independent
check of an Argon group if the provider prints one again remains as F536
left it; its README description now calls it a group, not a weekly pool.

## Test-first evidence

The tests-only commit is `06d7c54f4`; `captures/red.log` records that
commit before implementation. Its six affected targets fail. In particular:

```capture=docs/plan/notes/f1158-argon-pool/captures/red.log
AssertionError: True is not false
```

```capture=docs/plan/notes/f1158-argon-pool/captures/red.log
AssertionError: 'Gemini 4 Argon week' != None : 2026-10-18
```

`tools/agents/dashboard_lanes_test.py:QuotaCommandTest.test_a_saved_argon_row_is_dropped_without_new_meter_readings`
writes a future-reset Argon row alongside a current Claude session row,
then calls `quota` with a failed Claude meter and no agy readings. This
isolates retirement from the vanished-window and expired-reset paths;
it asserts the Argon row is absent and the current row is unchanged.
On the tests-only tree, the saved Argon row survives:

```capture=docs/plan/notes/f1158-argon-pool/captures/red.log
FAIL: test_a_saved_argon_row_is_dropped_without_new_meter_readings (__main__.QuotaCommandTest.test_a_saved_argon_row_is_dropped_without_new_meter_readings)
```

The removal is pinned by
`tools/agents/dashboard_lanes_test.py:UsageParsersTest`,
`tools/agents/dashboard_test.py:QuotaListTest.test_the_seed_has_no_retired_argon_pool`
and `tools/agents/quota_share_test.py:PaidTest.test_the_report_columns_name_only_current_weekly_pools`.
`tools/agents/harness_report_test.py:QuotaShareReportTest` exercises an
October ledger, saved panel, quota row and dashboard-history row, retaining
Gemini's original figures while omitting the Argon column.

## Checks

`captures/green.log` records the module tests and seed consumers, including
the cached-versus-executed result for each target. The fast tools suite was
not run: the 2026-11-19 Lands-first ruling suspends it until F1084 lands.
The coverage baseline and filesystem protocol are unchanged; these pure
host-tool checks need neither root nor a QEMU guest.

`captures/saved-row-green.log` includes the saved-row retirement case:

```capture=docs/plan/notes/f1158-argon-pool/captures/saved-row-green.log
Executed 3 out of 13 tests: 13 tests pass.
```

```capture=docs/plan/notes/f1158-argon-pool/captures/green.log
Executed 10 out of 12 tests: 12 tests pass.
```

```capture=docs/plan/notes/f1158-argon-pool/captures/repo-shape.log
//tools:repo_shape_test                                                  PASSED in 29.8s
```

The history check confirms the tests fail at the first commit and pass
with the implementation. The commit-subject check exits zero
(`captures/commit-subjects.log`). Both captures identify their checked tip.

```capture=docs/plan/notes/f1158-argon-pool/captures/test-first.log
test-first: ACCEPTED
```

The same capture includes the saved-row case among the failures at the
tests-only commit and records the implementation tip passing:

```capture=docs/plan/notes/f1158-argon-pool/captures/test-first.log
  failing: __main__.QuotaCommandTest.test_a_saved_argon_row_is_dropped_without_new_meter_readings
```

The tests-only commit's `Weakens:` reason replaces retired-pool
expectations with omission checks. The implementation commit's reason
retires the column while retaining checks of the remaining table cells;
it also renames the exhausted price fixture to an existing pool.
