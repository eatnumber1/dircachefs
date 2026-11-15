# F979: admission refused every job on a local pool

Main 485 (outage): Knuth's Yubaba run of c3d-qwen3.8-27b at 11:58Z was
refused: reservation accounting gave no answer, a ValueError that Yubaba
has no quota window (captures/local-pool-red.log shows the same refusal
in the tests).

## Cause

`reserved_decision` prices every pool that has a `meter`
(`_price_pool`), then asks `_headroom_decision`, which since c8479ac37
raises a ValueError (no quota window) when the pool's latest reading
names no reset.
Yubaba's meter is `availability_mark`, which writes no reading, so every
Yubaba job hit the raise once F941 (0bb6be792) sent local pools there.

## Fix

Under russ's one-perishable-pool model (Main 485: the window length is a
parameter; free and local pools are 0 s), `read_pools` gives a pool
metered only by availability marks `window_seconds = 0` when it sets
none, and `_headroom_decision` admits a zero-length window without a
reading: no ramp and no reserve, only concurrency and marks. A metered
pool with a nonzero window and no reading still refuses
(`test_a_metered_session_pool_cannot_silently_skip_reservations` in
`tools/agents/admission_reservations_test.py`).

## Captures

| File | What it shows |
|---|---|
| `captures/local-pool-red.log` | the new cases on main's code: 3 failures, each the no-quota-window refusal |
| `captures/local-pool-green.log` | the same target on the fix: 114 tests, OK |

On the live pools file and history, with a scratch ledger (not
captured): `yubaba/c3d-qwen3.8-27b` was refused (exit 3) on main's code,
admitted on the fix, and refused at the concurrency limit with one
Yubaba job running.

## The other pools without a reset

The live history (2026-11-15T11:57Z) has a fresh reading with a reset
for every pool that has one, except Yubaba and OpenCode Go five-hour.
The dashboard writes no history row for a Go window with no reset
(`dashboard.collect_pools`: "a five-hour window not begun has
neither"), so before the five-hour window starts, admission raises the
same error for every opencode-go job; with the exhaustion marks set
aside, `opencode-go/glm-5` was refused (exit 3) because OpenCode Go
five-hour had no quota window (a live run, not captured). Today the
opencode-go mark (until 2026-11-24T07:21Z) refuses those jobs first. This
fix leaves that case open; it needs a decision: either the dashboard
records a not-started reading with no reset, which many history readers
would have to accept, or admission reads a window not begun from the Go
meter itself.
