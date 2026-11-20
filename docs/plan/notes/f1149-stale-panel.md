# F1149: a stale /usage panel and the week rollover

Row: `docs/plan/followups/F1149.tsv` (Main 751). The Claude week reset at
2026-11-20 00:00 PST (08:00Z), and admission held foremen at its 89%
ceiling for about 3 hours, until Main recorded the reset by hand at
11:13Z.

## The cause

The refresh at 08:01:01Z read a panel that still showed the week that had
ended: 91% used, "Resets Nov 20, 12am (America/Los_Angeles)".
`tools/agents/dashboard_lanes.py:resolve_claude_reset` took a dated reset at
or before now for next year's, so the row was stored with the reset
2027-11-20T08:00:00Z, and `quota` added a `budget.json` row (91% at 08:01Z).
`budget.json` rows hold no reset; `week_reading_ok` bins them by the new
reading's reset (`week_window`), so with the true reset Nov 27 that row sat
in the new week and was its peak. Every later 1-2% reading fell more than
`WEEK_FALL_TOLERANCE` below it and was refused.

## The fix

`resolve_claude_reset` (with `dated_candidates` and `pick_reset`) now takes
the reset of last, this or next year that is after now and at most a `WEEK`
ahead (`WEEK` is the panel's longest window; no other bound was added). A
dated reset at or before now and less than a `WEEK` ago raises `StalePanel`:
the panel still shows the week that ended. `parse_claude_usage` records no
row for that pool, says so on stderr and lists the pool in its `stale`
argument; `quota` passes that list to `drop_unreported` with the reported
pools, so the previous quota row is not dropped as unreported, and no
`budget.json` row is added. `window_open` still drops that row when its
reset has passed, as on 2026-11-20, so after the outage's stale panel
`quota.json` had no week row until the new week's reading. The `stale` list
is an out-argument, not a second return value, so that
`parse_claude_usage`'s other callers (`tools/agents/dashboard.py` and
`tools/agents/quota_reading.py`) keep its one-value shape; only `quota` asks
for it. The year still rolls at the turn of a year (a Dec 28 reading of "Jan
3"), and a stale panel across New Year ("Dec 31" read on Jan 1) is stale,
not a reset a year ahead. A date neither a week back nor ahead is refused as
unreadable.

A time without a date (the session's) is today's, or tomorrow's when today's
is before now, as before (`undated_reset`; one at now stays today's, and
`window_open` then drops its row); it is never stale. Telling a stale
undated time from tomorrow's needs the session's five-hour length as the
bound, and the test panel `CLAUDE_USAGE_FIXTURE` puts its session reset
14h40m after the tests' clock. The session row also enters no `budget.json`
and no fall check, and each refresh replaces it, so it cannot become a
stored peak. Refusing a stale session panel is row F1154.

## The rollover

With the stale row refused, `week_window` already reads a rollover from the
dates: rows read before the old reset fall in the window before the new
reading's reset, so the fall check does not compare the new week's 1% with
the old 91%, and no `meter_resets.json` is needed. `meter-reset` stays for a
reset token, which zeroes a week without moving its reset (F1057).

The `budget.json` in the dashboard directory still holds the stale 91% row
at 08:01:01Z. Main's recorded reset at 11:13:04Z clears it: the fall check
counts only rows since that reset. Without that record the row would refuse
readings until the week's reset on Nov 27, when it leaves the window.

## What the tests pin

In `tools/agents/dashboard_lanes_test.py`:

- `UsageParsersTest.test_a_panel_still_showing_the_ended_week_is_stale`:
  the 08:01 panel (`STALE_WEEK_PANEL`), at the reset itself and a second
  before the next one, has no row.
- `test_a_reset_a_week_ahead_is_the_new_weeks` and
  `test_a_reset_a_week_back_is_not_a_stale_panel`: the two ends of the week.
  A fresh panel read at the reset itself (the refresh fires on the quarter
  hour) is the new week's; a week later the old panel is unreadable, not
  stale.
- `test_a_stale_panel_at_the_turn_of_the_year_is_stale`,
  `test_a_reset_across_new_year_ahead_takes_next_years_date`,
  `test_a_reset_neither_a_week_nor_a_year_back_is_unreadable`,
  `test_an_undated_reset_before_midnight_is_tomorrow` and
  `test_an_undated_reset_at_now_is_today` (as on main; it passes there).
- `QuotaCommandTest.test_a_week_rollover_needs_no_recorded_reset`: tonight's
  sequence with no `meter_resets.json`: 91% before 08:00Z, the stale panel
  (refused, and `quota.json` has no week row), then 1% with "Resets Nov 27"
  (accepted).
- `test_a_stale_panel_leaves_an_open_week_row` and
  `test_a_stale_row_already_in_budget_is_cleared_by_a_reset`.

Red: the tests commit 59af56de5, whose `dashboard_lanes.py` is main's
(`captures/red.txt`):

```capture=docs/plan/notes/f1149-stale-panel/captures/red.txt
AssertionError: Lists differ: [91, 91] != [91]
```

```capture=docs/plan/notes/f1149-stale-panel/captures/red.txt
Ran 328 tests in 14.785s

FAILED (failures=8)
```

Green: the fix commit b2ff43e78, test results not cached
(`captures/green.txt`):

```capture=docs/plan/notes/f1149-stale-panel/captures/green.txt
//tools/agents:admission_test                                            PASSED in 3.1s
//tools/agents:dashboard_lanes_test                                      PASSED in 12.8s
//tools/agents:dashboard_test                                            PASSED in 4.9s
//tools/agents:quota_reading_test                                        PASSED in 0.5s
```

No model in `formal/` reads a panel. `formal/admission_quota_duty.tla`
takes a meter's use as given and assumes it only rises inside a window
(`Produce`); `formal/admission_quota_planning.tla` has one reset at
`Horizon`. The stale panel broke that assumption (91% read into the new
week), and the fix restores it, so neither model changed.
