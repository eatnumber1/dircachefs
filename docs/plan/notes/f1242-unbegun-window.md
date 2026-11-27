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
of the meter must have been read within the window. A request that began
the window writes no row until a reading either, so a begun window of a
meter unread for a window is no answer too. Row F1243 keys the rule on a
reading with a null reset instead of the meter and window's names.

## The meters

Only Go's meter reports a window not begun, read from each meter's code:

- `opencode_go.py`: the five-hour window's `resetsAt` may be null, printed
  "not started"; `dashboard_lanes.parse_go_usage` gives it no reset, and
  `dashboard.py` records no history row of it. Go's week and month always
  have a reset and a row.
- `dashboard_lanes.parse_claude_usage` gives a row only to a panel block
  with a "Resets" line; `parse_agy_usage` gives one to the panel's reset
  text.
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

`formal/admission_reservation_ledger.tla` has `Lazy` windows, begun by a
reservation and ended a window later (`begun`, `age`). `ReadMeter` reads
the meter begun or not, so `unread` counts the window ends since the meter
was read, and `StaleMeterRefuses` refuses a meter unread for two window
ends, lazy or not. The reservation that begins an unbegun window restarts
its `age` (one on a begun window leaves it), and so puts off `unread`;
`since` counts the ticks since the meter was read, and
only `ReadMeter` restarts it. `UnbegunIsKnown`: while the meter was read
less than a window ago, an unbegun window admits a job that fits, however
many windows ago the last one ended. `LazyUnreadRefuses`: once it was not,
a lazy window admits nothing, begun or not. `rowless` counts the window
ends since a reading of a begun window; the policy `"refuse-unbegun"`,
production before the fix, refuses a window rowless for a whole window,
the known bug `known_bugs/admission_reservation_unbegun.cfg`. The
witnesses `MC_admission_reservation_ledger_lazy_stale.cfg`,
`_lazy_unread.cfg` and `_lazy_begun.cfg` violate `MeterNeverStale`,
`UnbegunReadWithinAWindow` and `BegunReadWithinAWindow`, so the lazy cell
reaches each stale state. `formal/README-admission-reservation-ledger.md`
has the rest.

The tests commit names `LazyUnreadRefuses` and `BegunReadWithinAWindow`
before a module defines them, so the lazy cell and the begun witness fail
first, at b5e06ff7b, in `captures/ledger_begun_witness_red_b5e06ff7b.log`;
Bazel ran those two and took the other twelve's results from its cache:

```capture=docs/plan/notes/f1242-unbegun-window/captures/ledger_begun_witness_red_b5e06ff7b.log
Executed 2 out of 14 tests: 12 tests pass and 2 fail locally.
```

With refusal only of an unbegun window, a request after the meter's last
reading began a window that admitted a second job up to
2 * WindowLength - 2 ticks after that reading. With the two invariants
defined but the old guard, the lazy cell's `LazyUnreadRefuses` fails, at
d7e353a22, in `captures/ledger_old_guard_red_d7e353a22.log`, while the
witness of a begun window passes:

```capture=docs/plan/notes/f1242-unbegun-window/captures/ledger_old_guard_red_d7e353a22.log
Error: Invariant LazyUnreadRefuses is violated.
```

```capture=docs/plan/notes/f1242-unbegun-window/captures/ledger_old_guard_red_d7e353a22.log
//formal:admission_reservation_ledger_lazy_begun_witness_test            PASSED in 1.3s
```

```capture=docs/plan/notes/f1242-unbegun-window/captures/ledger_old_guard_red_d7e353a22.log
Executed 14 out of 14 tests: 13 tests pass and 1 fails locally.
```

With the model, at 4e4878f74, every cell, witness and known bug passes, in
`captures/ledger_model_green_4e4878f74.log`, and again at 5f4706e20, where
one comprehension declares the three witnesses, in
`captures/ledger_green_5f4706e20.log`:

```capture=docs/plan/notes/f1242-unbegun-window/captures/ledger_model_green_4e4878f74.log
Executed 14 out of 14 tests: 14 tests pass.
```

```capture=docs/plan/notes/f1242-unbegun-window/captures/ledger_green_5f4706e20.log
Executed 14 out of 14 tests: 14 tests pass.
```

## The code

`admission_reservations_test.test_an_unbegun_go_window_is_known_at_zero`
fails first, at 76d4f5f18, in `captures/py_unbegun_red_76d4f5f18.log`,
with the outage's error:

```capture=docs/plan/notes/f1242-unbegun-window/captures/py_unbegun_red_76d4f5f18.log
AssertionError: 3 != 0 : admission: reservation accounting gave no answer (ValueError: expired quota window for gone): refused
```

It replaces F966's `test_an_unstarted_go_window_is_not_retired`, which
asserted that answer. `test_an_unbegun_go_window_does_not_stop_other_pools`
passes without the fix too: `check` prices only the pools the job draws.

Five tests fail at def5e1fd7, in
`captures/py_read_meter_red_def5e1fd7.log`, on a fix that
read every Go pool a window past its reset at zero, live meter or not: a
five-hour pool with no row (the history keeps a week, and an unbegun window
writes none) is no answer, an expired Go week and a five-hour window of a
meter read six hours ago or only unreadably are admitted, and a request four
hours and fifty minutes after the last window's reset is charged to a window
ending five hours after that reset, so its hold expires ten minutes later,
not five hours after the request:

```capture=docs/plan/notes/f1242-unbegun-window/captures/py_read_meter_red_def5e1fd7.log
AssertionError: 3 != 0 : admission: reservation accounting gave no answer (ValueError: no quota window for gone): refused
```

```capture=docs/plan/notes/f1242-unbegun-window/captures/py_read_meter_red_def5e1fd7.log
Executed 1 out of 1 test: 1 fails locally.
```

`test_a_meter_read_only_with_a_corrupt_row_is_not_live` fails at
7b162e0c5, in `captures/py_corrupt_row_red_7b162e0c5.log`, on a
`_meter_read_within` that read
the history's rows itself: a row of the meter's other pool whose use is not
points (missing, `"10"`, -1, `true`), or a valid row beside a corrupt one
of that pool, made the meter live. Its sixth case, a history element that
is no reading, refuses either way, since admission cannot read such a
history at all:

```capture=docs/plan/notes/f1242-unbegun-window/captures/py_corrupt_row_red_7b162e0c5.log
Executed 1 out of 1 test: 1 fails locally.
```

`new_window_readings` reads a window of `LAZY_WINDOWS` with no row, or a
reset at or before now, at zero, resetting a window from now, only while
`_meter_read_within` finds another pool of its meter read less than a
window ago, through `readings_at`. The test
`test_a_go_window_begun_since_the_meter_was_read_is_stale` pins the begun
window the model refuses: the code reads it as unbegun, and the test passes
on the code as it was, at 0f1ee3b8f, in
`captures/py_begun_green_0f1ee3b8f.log`:

```capture=docs/plan/notes/f1242-unbegun-window/captures/py_begun_green_0f1ee3b8f.log
Executed 1 out of 1 test: 1 test passes.
```

At 443d0c7b1 the admission, foreman and dashboard tests pass, in
`captures/py_green_443d0c7b1.log`:

```capture=docs/plan/notes/f1242-unbegun-window/captures/py_green_443d0c7b1.log
//tools/agents:admission_reservations_test                               PASSED in 4.0s
```

```capture=docs/plan/notes/f1242-unbegun-window/captures/py_green_443d0c7b1.log
Executed 4 out of 4 tests: 4 tests pass.
```

`_reset_readings` reads the other pool through `readings_at` and raises on
a row with no reset, so such a row leaves its pool with no reading even
beside a valid row, which `_meter_read_within` used to read. The
corrupt-row test's cases with no reset, a null reset, and no reset beside
a valid row pass at 83e40c1f3, in
`captures/py_reset_less_green_83e40c1f3.log`:

```capture=docs/plan/notes/f1242-unbegun-window/captures/py_reset_less_green_83e40c1f3.log
Executed 1 out of 1 test: 1 test passes.
```

With `admission.py` as it was before `_reset_readings`, the same tree
fails the case beside a valid row, and only it, in
`captures/py_reset_less_mutant_83e40c1f3.log`:

```capture=docs/plan/notes/f1242-unbegun-window/captures/py_reset_less_mutant_83e40c1f3.log
FAIL: test_a_meter_read_only_with_a_corrupt_row_is_not_live (__main__.ReservationTest.test_a_meter_read_only_with_a_corrupt_row_is_not_live) [no resets beside an older valid row]
```

## The captures

The captures with per-target lines passed `--test_summary=short`. The
others, `py_unbegun_red_76d4f5f18.log`, `py_read_meter_red_def5e1fd7.log`
and `py_corrupt_row_red_7b162e0c5.log`, did not, and the lane's
`user.bazelrc` sets `test --test_summary=terse`, which keeps only the
failing targets and the "Executed" line. The history checks
(`test_first_tool`, `weakens_tool`) are run before the branch is sent;
their logs are not kept as captures.

The quoted captures name 76d4f5f18, def5e1fd7, 7b162e0c5, b5e06ff7b,
d7e353a22, 4e4878f74, 5f4706e20, 0f1ee3b8f, 443d0c7b1 and 83e40c1f3, kept
as `refs/keep/f1242-cap-76d4f5f18`, `refs/keep/f1242-cap-def5e1fd7`,
`refs/keep/f1242-cap-7b162e0c5`, `refs/keep/f1242-cap-b5e06ff7b`,
`refs/keep/f1242-cap-d7e353a22`, `refs/keep/f1242-cap-4e4878f74`,
`refs/keep/f1242-cap-5f4706e20`, `refs/keep/f1242-cap-0f1ee3b8f`,
`refs/keep/f1242-cap-443d0c7b1` and `refs/keep/f1242-cap-83e40c1f3`.
76d4f5f18 and 83e40c1f3 have their branch commits' exact trees. The
history dropped comment lines and note text that cited reviews after the
other runs, so their trees differ from their commits' in those: b5e06ff7b
and 4e4878f74 in comments and the note, 0f1ee3b8f in the note. Those of
def5e1fd7 and 7b162e0c5 differ in comments, 5f4706e20's in comments and the
note, and 443d0c7b1's in the note, and all four lack the row
`docs/plan/followups/F1234.tsv`, which the plan commit that opens F1243
adds. `git diff` of a keep ref against its commit shows the difference;
each commit's message names it and quotes the capture. d7e353a22 is no
branch commit:
it is the old guard with the new invariants and a single comprehension
for the witnesses, kept to show the fix is needed. The mutant's diff is
`git diff` of the commit that added `_reset_readings`, reversed, on
`admission.py`.

## The Weakens judgments

russ judged the branch's three `Weakens:` reasons on 2026-11-27: "Accept
all three" (relayed by Main). They are the commit that replaces F966's
`test_an_unstarted_go_window_is_not_retired` with the test of an unbegun
window known at zero, the commit that names the Go fixture's pools'
windows, and the commit that declares the lazy witnesses in one
comprehension. The judgment holds for those reasons whatever the commits'
hashes.
