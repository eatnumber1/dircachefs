# Window reservation accounting

Main messages 373-374 establish the current reconciliation contract:
provider coverage is uncertain until measured; retain a charge even after
completion, never release it just because a meter reading is newer, void
it at its own window reset, and retain nothing for a zero-length window.
Uncertain holds record provider, reservation, age and owner in the report.
F949 tracks the measurement, pending russ's external read-access decision.
No external readings or completion logs were inspected for this chunk.

## Model and implementation correspondence

`admission_reservation_ledger.tla:Reserve` is the admission transaction:
meter plus all outstanding whole-job envelopes plus the proposed envelope
must fit the ceiling. `ReadMeter` permits arbitrarily stale backing
observations but never clears a hold under the uncertain policy.
`Complete` records completion without releasing its reservation.
`Tick` resets the accounting window. `Reported` retains a coverage event
for every held job, including one whose work has completed.

`admission_reservations.transaction` keeps a stable-file lock across ledger
read, window reconciliation, every selected pool's decision and the atomic
ledger replacement. `admission.reserved_decision` passes shared outstanding
charges into ordinary admission before any exemption can return success.
The model's one transaction corresponds to that whole lock interval, not
to separate unlocked reads followed by writes. The CLI tests use competing
threads with separate real lock descriptors and one shared file.

The production ledger does not need completion to release anything under
this policy: **all** reservations are conservatively held until reset and
all uncertain holds are recorded, active or completed. No elapsed-time
guess about completion or backing coverage is used. The report retains
events after expiry, and updates current age without repeatedly adding
events for the same reservation/pool. Multi-pool charges expire separately.

The positive cells check zero-, unit- and longer-window accounting,
`CeilingSafe`, `UncertainHeld`, `ZeroHoldsNothing`, `Reported` and time
progress. The mutation that clears completed charges on a newer but stale
reading actually fails before being registered as an expected failure:

```capture=docs/plan/notes/f941-admission-service/captures/meter-reconciliation-red.log
Error: Invariant CeilingSafe is violated.
```

## Conditional safety argument

This is a mathematical argument for arbitrary finite model inputs, not a
claim that bounded TLC configurations prove an unbounded theorem.
Within a positive window, holds equal charges made in that window, whether
or not those jobs complete. Initially both sums and usage are zero. A
reservation can add its bound only when meter plus existing bounds plus
that bound fits the ceiling. The meter is nonnegative, so the new sum of
bounds fits too. If actual job costs obey the supplied envelopes, their
sum is at most that reservation sum. Completion and newer meter readings
do not reduce the held sum. At reset both window usage and its holds vanish.
Induction on these transitions gives `CeilingSafe`. Zero-window cells hold
nothing and check physical fit against the current instant's meter instead.

The model charges cost at launch, as does the quota reference. A job that
continues consuming after reset must be charged in the new window in a
streaming-cost model; this argument does not bound such spend using an
expired reservation. It also assumes the meter and configured window are
the backing's, all counted spend fits the envelopes, and the wall clock
identifies reset correctly. General service/demand/dispatch breach handling
and streaming correspondence remain later F941 work, not claims of this
accounting chunk.

The deliberately conservative meter-plus-held sum can count reflected
spend twice. Main bounds that artificial scarcity by the charged window,
not by an arbitrary retention interval. This is the authorized intermediate
policy until measured provider coverage can safely settle a charge sooner.
