# F1242: an unbegun OpenCode Go window is known, not stale

Admission refused every Go launch with "reservation accounting gave no
answer (ValueError: expired quota window for OpenCode Go five-hour)". The
Go five-hour window begins at its first request. Once one has ended and no
request has begun the next, the Go meter reports the window as not started
(`opencode_go.py`, a null `resetsAt`), and `dashboard.py` records no
history row of it. So the last row of the pool stays the ended window's.
`admission.new_window_readings` reads a reset less than one window ago as a
new window at zero (F966), but a reset a whole window ago or more as a
stale meter, no answer. On 2026-11-25 the last five-hour row reset at
14:30:01Z, and at 03:54Z the next day there was still no row, while the
same meter wrote the week's and the month's rows at 03:51:54Z (Main's read
of the live history, 2026-11-26, row F1242, not russ's words).

The fix (Main's choice, 2026-11-25, row F1242, not russ's words): a window
the meter has not reported begun is a known state, use zero until a
request begins it. Only Go's five-hour window is begun by a request
(`admission.LAZY_WINDOWS`). It is known only while the meter is live: a
dead poller or a failing credential writes no row either, so another pool
of the meter must have been read within the window. Row F1243 keys the rule
on a reading with a null reset instead of the meter and window's names.

## The meters

Only Go's meter reports a window not begun, read from each meter's code:

- `opencode_go.py`: the five-hour window's `resetsAt` may be null, printed
  "not started"; `dashboard_lanes.parse_go_usage` gives it no reset, and
  `dashboard.py` records no history row of it. Go's week and month always
  have a reset and a row.
- `dashboard_lanes.parse_claude_usage` rows only a panel block with a
  "Resets" line; `parse_agy_usage` rows the panel's reset text.
- `codex_meter.py` needs each window's `reset_at`; `cloudflare_meter.py`'s
  reset is the next UTC midnight and `ollama_meter.py`'s the period's end.
- `minimax_meter.parse_windows` needs each window's end time, its reset,
  and refuses a reply without one. The MiniMax plan is cancelled, and F1234
  deletes the meter.
- `console_balance.py` needs the grant's `expires_at`, the month's reset,
  and refuses a reply without one.

A window the other meters stop showing is retired (`retired_pools`) while
their meter reads another of its windows: admitted and not charged.

## The model

`formal/admission_reservation_ledger.tla` gains `Lazy` windows, begun by a
reservation and ended a window later (`begun`, `age`). `ReadMeter` reads
the meter begun or not, so `unread` counts the window ends since the meter
was read, and `StaleMeterRefuses` refuses a meter unread for two window
ends, lazy or not. A reservation restarts a lazy window's `age`, and so
puts off `unread`; `since` counts the ticks since the meter was read, and
only `ReadMeter` restarts it. `UnbegunIsKnown`: while the meter was read
less than a window ago (`since`), an unbegun window admits a job that
fits, however many windows ago the last one ended; `UnbegunStaleRefuses`:
once it was not, an unbegun window admits nothing. `rowless` counts the
window ends since a reading of a begun window; the policy
`"refuse-unbegun"`, production before the fix, refuses a window rowless
for a whole window, the known bug
`known_bugs/admission_reservation_unbegun.cfg`. The witnesses
`MC_admission_reservation_ledger_lazy_stale.cfg` and
`MC_admission_reservation_ledger_lazy_unread.cfg` violate `MeterNeverStale`
and `UnbegunReadWithinAWindow`, so the lazy cell reaches both stale states.
`formal/README-admission-reservation-ledger.md` has the rest.

The first form of the model, at 1df35f694 and ff702a7b6, read no unbegun
window, so its lazy cell never reached a stale meter. Its tests failed
first, in `captures/ledger_red.log`, since no module defined the invariant:

```capture=docs/plan/notes/f1242-unbegun-window/captures/ledger_red.log
Error: The invariant UnbegunIsKnown specified in the configuration file
```

```capture=docs/plan/notes/f1242-unbegun-window/captures/ledger_red.log
Executed 11 out of 11 tests: 9 tests pass and 2 fail locally.
```

and passed with that model, in `captures/ledger_green.log`:

```capture=docs/plan/notes/f1242-unbegun-window/captures/ledger_green.log
Executed 11 out of 11 tests: 11 tests pass.
```

The witness fails first, at 5a9c728b7, in `captures/r2_ledger_red.log`:

```capture=docs/plan/notes/f1242-unbegun-window/captures/r2_ledger_red.log
Error: The invariant MeterNeverStale specified in the configuration file
```

With the model, at 23277a2c7, every cell, witness and known bug passes, in
`captures/r2_ledger_green.log`:

```capture=docs/plan/notes/f1242-unbegun-window/captures/r2_ledger_green.log
Executed 12 out of 12 tests: 12 tests pass.
```

That model let a reservation restart the age that `unread` counted, so an
unbegun window of a dead meter stayed known for nearly four windows
(4 * WindowLength - 2 ticks). The
lazy cell's `UnbegunStaleRefuses` and the witness `_lazy_unread.cfg` fail
first, at 6728ac0ab, in `captures/r3_ledger_red.log`:

```capture=docs/plan/notes/f1242-unbegun-window/captures/r3_ledger_red.log
Error: The invariant UnbegunStaleRefuses specified in the configuration file
```

```capture=docs/plan/notes/f1242-unbegun-window/captures/r3_ledger_red.log
Executed 2 out of 13 tests: 11 tests pass and 2 fail locally.
```

With `since`, at 515413af5, every cell, witness and known bug passes, in
`captures/r3_ledger_green.log`:

```capture=docs/plan/notes/f1242-unbegun-window/captures/r3_ledger_green.log
Executed 13 out of 13 tests: 13 tests pass.
```

## The code

`admission_reservations_test.test_an_unbegun_go_window_is_known_at_zero`
fails first, at 76d4f5f18, in `captures/py_red.log`, with the outage's
error:

```capture=docs/plan/notes/f1242-unbegun-window/captures/py_red.log
AssertionError: 3 != 0 : admission: reservation accounting gave no answer (ValueError: expired quota window for gone): refused
```

It replaces F966's `test_an_unstarted_go_window_is_not_retired`, which
asserted that answer. `test_an_unbegun_go_window_does_not_stop_other_pools`
passed before the fix too: `check` prices only the pools the job draws.
The first fix, at 7e45ee091, read every Go pool a window past its reset at
zero, whether or not the meter was live, and only past a whole window:

```capture=docs/plan/notes/f1242-unbegun-window/captures/py_green.log
Executed 4 out of 4 tests: 4 tests pass.
```

Five tests fail on it, at def5e1fd7, in `captures/r2_py_red.log`: a
five-hour pool with no row (the history keeps a week, and an unbegun window
writes none) is no answer, an expired Go week and a five-hour window of a
meter read six hours ago or only unreadably are admitted, and a request ten
minutes before the reset is charged to the reset, so its hold expires a
minute after it:

```capture=docs/plan/notes/f1242-unbegun-window/captures/r2_py_red.log
AssertionError: 3 != 0 : admission: reservation accounting gave no answer (ValueError: no quota window for gone): refused
```

```capture=docs/plan/notes/f1242-unbegun-window/captures/r2_py_red.log
Executed 1 out of 1 test: 1 fails locally.
```

With the fix, at 63a512bbf, `new_window_readings` reads a window of
`LAZY_WINDOWS` with no row, or a reset at or before now, at zero, resetting
a window from now, only while `_meter_read_within` finds another pool of
its meter read within a window; the admission, foreman and dashboard tests
pass, in `captures/r2_py_green.log`:

```capture=docs/plan/notes/f1242-unbegun-window/captures/r2_py_green.log
Executed 4 out of 4 tests: 4 tests pass.
```

`_meter_read_within` read the history's rows itself, so a row of the
meter's other pool whose use is not points (missing, `"10"`, -1, `true`),
or a valid row beside a corrupt one of that pool, made the meter live.
`test_a_meter_read_only_with_a_corrupt_row_is_not_live` fails first in
those five cases, at 7b162e0c5, in `captures/r3_py_red.log`; its sixth, a
history element that is no reading, already refused, since admission
cannot read such a history at all:

```capture=docs/plan/notes/f1242-unbegun-window/captures/r3_py_red.log
Executed 1 out of 1 test: 1 fails locally.
```

With the fix, at ca79cbe5f, the other pools are read through
`readings_at`, as admission reads any pool, and a pool that cannot be read
has no reading, in `captures/r3_py_green.log`:

```capture=docs/plan/notes/f1242-unbegun-window/captures/r3_py_green.log
Executed 4 out of 4 tests: 4 tests pass.
```

The history checks (`test_first_tool`, `weakens_tool`) are run before
the branch is sent; their logs are not kept as captures.

The captures name 1df35f694, ff702a7b6, 76d4f5f18, 7e45ee091, 5a9c728b7,
23277a2c7, def5e1fd7, 63a512bbf, 6728ac0ab, 515413af5, 7b162e0c5 and
ca79cbe5f, kept as
`refs/keep/f1242-cap-1df35f694`, `refs/keep/f1242-cap-ff702a7b6`,
`refs/keep/f1242-cap-76d4f5f18`, `refs/keep/f1242-cap-7e45ee091`,
`refs/keep/f1242-cap-5a9c728b7`, `refs/keep/f1242-cap-23277a2c7`,
`refs/keep/f1242-cap-def5e1fd7`, `refs/keep/f1242-cap-63a512bbf`,
`refs/keep/f1242-cap-6728ac0ab`, `refs/keep/f1242-cap-515413af5`,
`refs/keep/f1242-cap-7b162e0c5` and `refs/keep/f1242-cap-ca79cbe5f`. The
branch's commits have their trees, with messages that quote them.
