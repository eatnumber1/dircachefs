# F1158: delete the Argon pool and row handling

## Decision and production path

russ, 2026-11-20: "You can delete historical things that aren't used
anymore; that's what the git history is for. Keeping it would violate
the combination of the two rules of 'no dead code' and 'English is code
for AIs'." Delete the separate pool, column and model-specific handling,
not just the current meter. The alternative, retaining pre-2026-11-05
attribution and an optional foreman group, is rejected by this ruling.
F536's observation explains why the pool became unused; it does not
require retaining historical billing logic. Git history holds that logic.
No local configuration was read or changed.

The seed and example pools, `dashboard_lanes.ARGON_WEEK`, the panel
mapping and the `quota_share.POOLS` column were removed in `7e607674f`.
That commit also adds `r["pool"] in POOL_ORDER` in
`tools/agents/dashboard_lanes.py:quota`: saved rows outside the current
pool list are dropped even without a fresh reading or an expired reset.
`QuotaCommandTest.test_a_saved_argon_row_is_dropped_without_new_meter_readings`
in `tools/agents/dashboard_lanes_test.py` exercises that path.
`QuotaCommandTest.test_a_saved_argon_row_is_dropped_with_fresh_gemini_readings`
in the same file pins the filter when a fresh Gemini reading is available.

`tools/agents/quota_share.py:pool_of` now uses only the general agy rule:
any model starting with `gemini` draws Gemini week at any date, including
before 2026-11-05 and with no date. Thus `gemini-4-argon-high` draws Gemini
week; a bare `argon` model has no weekly pool under this rule. An agy
Claude/GPT model draws its existing week. `cost_data.row_job` and
`pool_draws.run_draws` inherit this classification without a date exception.
October reports include those Gemini-model tokens in the Gemini
denominator; old separate meter readings are still ignored, not converted
to Gemini readings. `harness_report_test.py:QuotaShareReportTest` checks
the resulting table: 4,500,000 Gemini tokens, rather than 4,000,000.

`tools/agents/foreman.py:AGY_POOL_GROUPS` contains only Gemini Models and
Claude and GPT. `agy_pool_group` no longer accepts a panel or recognizes
Argon: Claude/GPT names use their group, everything else uses Gemini.
`tools/agents/foreman_test.py:ForemanTest.test_agy_pool_group_follows_the_model`
exercises this ordinary path. The former conditional-group tests and
unused panel constant are deleted. Screen driver's duplicate foreman
meter remains disabled in favor of its own Gemini guard; its comment no
longer claims an Argon workaround.

The README describes only current pools and general attribution. The
older Argon and F1155 notes point here. Remaining Argon mentions under
tools are model identities, model routes, model-name examples, historical
review provenance, regression inputs for rejected meter rows, or generic
saved-state rendering fixtures. None defines a pool or special row path.
`cost_data.py`'s model-name example stays. Saved-state renderer fixtures
exercise arbitrary names, not parsing, admission or pool configuration.

## Test-first slices and captures

The original slice starts at tests-only `8c8fab894` and ends at
implementation `7e607674f`. `captures/red.log` records the seed-deletion
test failing while the seed still contains the retired pool:

```capture=docs/plan/notes/f1158-argon-pool/captures/red.log
FAIL: test_the_seed_has_no_retired_argon_pool (__main__.QuotaListTest.test_the_seed_has_no_retired_argon_pool)
```

The same capture records the report-column deletion test failing while
the old column is still present:

```capture=docs/plan/notes/f1158-argon-pool/captures/red.log
FAIL: test_the_report_columns_name_only_current_weekly_pools (__main__.PaidTest.test_the_report_columns_name_only_current_weekly_pools)
```

It also records the panel-mapping deletion test failing because an
Argon-only panel still produces a reading:

```capture=docs/plan/notes/f1158-argon-pool/captures/red.log
FAIL: test_an_argon_only_panel_is_not_a_gemini_reading (__main__.UsageParsersTest.test_an_argon_only_panel_is_not_a_gemini_reading)
```

The saved-row deletion test fails there because a future-reset retired
row survives without a new meter reading:

```capture=docs/plan/notes/f1158-argon-pool/captures/red.log
FAIL: test_a_saved_argon_row_is_dropped_without_new_meter_readings (__main__.QuotaCommandTest.test_a_saved_argon_row_is_dropped_without_new_meter_readings)
```

`captures/saved-row-green.log` records the 13-target saved-row run.

The general-attribution slice starts at tests-only `b71ded50f` and ends
at implementation `3d7401491`. `captures/ruling-red.log`
was captured at that tests-only commit: all five affected targets fail,
including historical attribution, report totals and foreman's separate
group.

```capture=docs/plan/notes/f1158-argon-pool/captures/ruling-red.log
AssertionError: None != 'Gemini week' : 2026-10-18
```

`captures/ruling-green.log`, `captures/ruling-test-first.log` and
`captures/ruling-subjects.log` cover `c77f39821`.
`captures/reword-checks.log`, `captures/reword-test-first.log` and
`captures/reword-subjects.log` cover `e8555f02b`.
`captures/r5-checks.log`, `captures/r5-test-first.log` and
`captures/r5-subjects.log` cover `c5efdfbd6` (run as `095c83828`, the
same tree before its message was reworded).
`captures/remap-checks.log`, `captures/remap-test-first.log` and
`captures/remap-subjects.log` cover `d71751989`, which names
`c5efdfbd6` in the r5 headers.

`captures/fix-green.log` records the required 13-target check;
`captures/fix-test-first.log` records the history check from `b71ded50f`;
`captures/fix-subjects.log` records the subject check from `33442819c`.
Their `code:` headers name the committed cleanup of tests and notes.

`captures/test-first.log` records the saved-row history check from
`8c8fab894`; its header names `1bfec2db8`, and `4dc3f6f79` committed
that run in place of the one `1fabf1ab9` first committed.
`captures/saved-row-shape.log` records the repo-shape check of the
saved-row evidence; its header names `34d04ea87` with the updated
evidence staged, and `4dc3f6f79` committed it.

The commits after the remap captures change only the row and this
note; the tip's repo-shape check covers them.

These pure host-tool checks require neither root nor a guest kernel.
No filesystem protocol, concurrency mechanism or coverage baseline changes.
The fast tools suite is not run under the 2026-11-19 Lands-first ruling
until F1084 lands; land's presubmit owns the suite.
