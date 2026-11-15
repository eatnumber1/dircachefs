# F983: completed charges held the Claude week to its reset

Main 490, 491 (outage): from 04:44 PST on 2026-11-15 admission refused
every Claude turn, Main's subagents and every coordinator's own turns
included: "Claude week at 44.0% plus 49.03 reserved and 2.08 job points
exceeds its ceiling of 93.0%".

## Cause

Since F941, `admission_reservations.Ledger.reconcile` releases a
completed charge before its window ends only with measured coverage
(`measured_coverage`, F949). The Claude week has no measured lag, so
the charges of 38 completed jobs (49.03 points) were held to the
week's reset, Friday, while the meter already counted their spend.
Main released them by hand; the backup is
`~/.cache/dcfs/admission_reservations.json.bak-2026-11-15-release`.

## Model

`formal/admission_reservation_release.tla` (README section "Release
after the lag") adds completed charges, meter readings that count a
turn's spend only after a lag, coordinators whose own turns go
through admission, paused coordinators, and the liveness property
`FitTurnAdmitted`. Tonight's rule (`known_bugs/admission_release_hold.cfg`)
and a quota hold for a paused coordinator's waiting turn
(`known_bugs/admission_release_paused_hold.cfg`) both violate it; the
lag release, with and without a paused coordinator, passes.

## Fix

Main 491 ruled that completed charges must never hold a pool to its
window end; the length of the lag is not ruled. `reconcile` falls back to
`UNMEASURED_COVERAGE` where no valid coverage entry names the pool: a
completed charge releases at a same-window reading an hour after
completion. The hour is an assumption awaiting Main's confirmation, not
a measurement (F949 measured the ChatGPT meter's lag at under a minute;
the dashboard reads about four times an hour). The Claude meters' lag is
not measured: the ledger's `completed_at` and the history's timestamped
readings bound it only to the reading interval, about 15 minutes, and
the meter counts every Claude session, interactive ones included, so a
step in it cannot be tied to one job's completion. A charge whose job
has not completed is still held to its reset.

Hamming's seat f983a asked that an invalid coverage entry hold its
charge to the reset, since it may cite a longer lag (the commits "F983:
admission: tests: an invalid coverage entry holds its charge" and "F983:
admission: only a pool with no coverage entry gets the hour"). The seat
f983b found that this cannot reach production: the dashboard drops an
invalid calibration (`admission._coverage`), and a file with no
calibration has no `coverage` key, which the hold rule read as invalid,
so every pool would have been held to its reset again. Main 491's rule
wins: every pool without a valid entry, an unreadable file included,
gets the hour ("F983: admission: no valid entry gets the hour; expiry
releases none"), so no production case takes the model's `hold` rule
for a completed charge.
The same seat found that the expiry passes before pricing, in `reserve`
and in `reservation-report` reconciled without the measurements, which
released at the hour a charge whose pool's measured lag is longer; they
now release nothing (`admission_reservations.NOT_READ`).

## Liveness scan (3a)

A deferred coordinator's P3 ("unread, no drainer") was reported once per
oldest unread after 30 minutes, but each sweep's try of the coordinator
started a drainer for a moment, which cleared the ledger entry, so the
next scans reported it again: 219 notices to Corbato in six hours
(archived in `~/.cache/dcfs/inbox-archive-2026-11-15/`). P3 now skips a
deferred coordinator at any age.

Left: a P3 of a coordinator that is not deferred is still re-sent when
its finding clears and recurs, since the dedup model
(`formal/liveness_scan.tla`) clears an entry on a scan that does not see
it. Changing that is a change to the model's contract.

## Paused coordinators (3b)

`admission_policy --queued-from-sessions` counts every session with a
non-empty inbox as queued work, so a waiting inbox turn holds quota.
Production has no marker for a paused coordinator (the session files
carry `mode` "interactive" only), so 3b waits on Main's definition. The
same reader counts every inbox entry, read ones included (it does not
subtract `.mark`).

## Captures

| File | What it shows |
|---|---|
| `captures/model-hold-counterexample.log` | TLC: the hold rule violates `FitTurnAdmitted` |
| `captures/model-paused_hold-counterexample.log` | TLC: a paused hold violates it |
| `captures/release-red.log` | the release test on main's code: refused |
| `captures/release-green.log` | the same on the fix: OK |
| `captures/invalid-coverage-red.log` | f983a's hold for an invalid entry, since reversed: 5 failures |
| `captures/invalid-coverage-green.log` | the same on the fix: OK |
| `captures/every-reconcile-red.log` | 7 failures: invalid or absent coverage held to the reset, and an expiry pass released a charge under a three-hour lag |
| `captures/every-reconcile-green.log` | the same on the fix: OK |
| `captures/deferred-notice-red.log` | the P3 tests on main's code: 2 failures |
| `captures/deferred-notice-green.log` | the same on the fix: 83 tests, OK |
