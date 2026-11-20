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
mapping and the `quota_share.POOLS` column were removed in `05ea06ed3`.
That commit also adds `r["pool"] in POOL_ORDER` in
`tools/agents/dashboard_lanes.py:quota`: saved rows outside the current
pool list are dropped even without a fresh reading or an expired reset.
`QuotaCommandTest.test_a_saved_argon_row_is_dropped_without_new_meter_readings`
in `tools/agents/dashboard_lanes_test.py` exercises that path.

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
`ForemanTest`'s model-group and retired-group job cases exercise this
ordinary path. The former conditional-group tests and unused panel
constant are deleted. Screen driver's duplicate foreman meter remains
disabled in favor of its own Gemini guard; its comment no longer claims
an Argon workaround.

The README describes only current pools and general attribution. The
older Argon and F1155 notes point here. Remaining Argon mentions under
tools are model identities, model routes, model-name examples, historical
review provenance, regression inputs for rejected meter rows, or generic
saved-state rendering fixtures. None defines a pool or special row path.
`cost_data.py`'s model-name example stays. Saved-state renderer fixtures
exercise arbitrary names, not parsing, admission or pool configuration.

## Test-first slices and captures

The original slice starts at tests-only `06d7c54f4` and ends at
implementation `05ea06ed3`: `captures/red.log` backs seed, column, panel
and saved-row deletion. The earlier `captures/green.log` ran 12 targets
before the test rename in `0d15468c2`; it is not evidence for the final
tree. `captures/saved-row-green.log` records the later 13-target run.

The general-attribution slice starts at tests-only `d4783440a` and ends
at implementation `92996bb73`. `captures/ruling-red.log`
was captured at that tests-only commit: all five affected targets fail,
including historical attribution, report totals and foreman's separate
group.

```capture=docs/plan/notes/f1158-argon-pool/captures/ruling-red.log
AssertionError: None != 'Gemini week' : 2026-10-18
```

`captures/ruling-green.log` records the required module and repo-shape
targets at the revision named in its `code:` header, with Bazel's
cached/executed results.
`captures/ruling-test-first.log` records the history check from
`d4783440a` through its header's revision. `captures/ruling-subjects.log`
records the subject check from `33442819c` through its header's revision
(exit zero, no output). Captures are taken at the committed fix tip;
the subsequent evidence-only commit stores those outputs without
changing executable code. Each header identifies the checked revision,
not the commit that stores the capture.

These pure host-tool checks require neither root nor a guest kernel.
No filesystem protocol, concurrency mechanism or coverage baseline changes.
The fast tools suite is not run under the 2026-11-19 Lands-first ruling
until F1084 lands; land's presubmit owns the suite.
