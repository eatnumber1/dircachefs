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
14:30:01Z, and at 03:54Z the next day there was still no row (Main's read
of the live history, 2026-11-26, row F1242, not russ's words).

The fix (Main's choice, 2026-11-25, row F1242, not russ's words): a window
the meter has not reported begun is a known state, use zero until a
request begins it. Only Go's meter reports such a window; the comment at
`admission.UNRECORDED_UNSTARTED_METERS` lists the meters read. Row F1243
keys the rule on a reading with a null reset instead of the meter's name.

## The meters

Only Go's meter reports a window not begun, read from each meter's code:

- `opencode_go.py`: the five-hour window's `resetsAt` may be null, printed
  "not started"; `dashboard_lanes.parse_go_usage` gives it no reset, and
  `dashboard.py` records no history row of it.
- `dashboard_lanes.parse_claude_usage` rows only a panel block with a
  "Resets" line; `parse_agy_usage` rows the panel's reset text.
- `codex_meter.py` needs each window's `reset_at`; `cloudflare_meter.py`'s
  reset is the next UTC midnight and `ollama_meter.py`'s the period's end.

A window the other meters stop showing is retired (`retired_pools`) while
their meter reads another of its windows: admitted and not charged.

## The model

`formal/admission_reservation_ledger.tla` gains `Lazy` windows, begun by a
reservation and ended a window later, with `begun` and `age`. An unbegun
window admits a job that fits, however many windows ago the last one
ended (`UnbegunIsKnown`); the policy `"refuse-unbegun"` is production
before the fix, the known bug `known_bugs/admission_reservation_unbegun.cfg`.
The meter reads no unbegun window, and `StaleMeterRefuses` holds of begun
windows only, which with `Lazy = FALSE`, every older cell, is all of them.

The tests fail first, at 1df35f694, in `captures/ledger_red.log`, since no
module defines the invariant:

```capture=docs/plan/notes/f1242-unbegun-window/captures/ledger_red.log
Error: The invariant UnbegunIsKnown specified in the configuration file
```

```capture=docs/plan/notes/f1242-unbegun-window/captures/ledger_red.log
Executed 11 out of 11 tests: 9 tests pass and 2 fail locally.
```

With the model, at ff702a7b6, in `captures/ledger_green.log`, the lazy
cell holds and the known bug finds `UnbegunIsKnown` violated:

```capture=docs/plan/notes/f1242-unbegun-window/captures/ledger_green.log
Executed 11 out of 11 tests: 11 tests pass.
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

With the fix, at 7e45ee091, `new_window_readings` adds, for a Go pool
whose reset is a whole window ago or more, a reading taken now at zero
that resets a window from now; the admission, foreman and dashboard
tests pass, in `captures/py_green.log`:

```capture=docs/plan/notes/f1242-unbegun-window/captures/py_green.log
Executed 4 out of 4 tests: 4 tests pass.
```

The captures name 1df35f694, ff702a7b6, 76d4f5f18 and 7e45ee091, kept as
`refs/keep/f1242-cap-1df35f694`, `refs/keep/f1242-cap-ff702a7b6`,
`refs/keep/f1242-cap-76d4f5f18` and `refs/keep/f1242-cap-7e45ee091`. The
branch's commits have their trees, with messages that quote them.
