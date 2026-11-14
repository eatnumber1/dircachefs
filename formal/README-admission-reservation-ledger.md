# Window reservation accounting

Main messages 373-374 establish the reconciliation contract: provider
coverage is uncertain until measured; retain a charge even after
completion, never release it just because a meter reading is newer, void
it at its own window reset, and retain nothing for a zero-length window.
Uncertain holds record provider, reservation, age and owner in the report.
A pool with a cited lag calibration may release a completed charge sooner
(F949; "Measured coverage" below); every other pool is coverage uncertain.

Main messages 376/378 correct the missing-cost policy: an explicit envelope
is used where present, otherwise a measured pool/job-kind maximum is charged;
with neither, admit otherwise-fit work uncharged and report `cost unbounded`.
The original fail-closed rule for absent envelopes is withdrawn. The
dashboard's refresh writes the measurements (`admission.py measure`); the
tests of measured fallback use cited synthetic samples.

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

For a coverage-uncertain pool the production ledger releases nothing on
completion: its reservations are held until reset and all uncertain holds
are recorded, active or completed. No elapsed-time guess about completion
or backing coverage is used. A pool with a measured lag is the exception,
modelled separately below. The report retains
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

## Missing-cost conservation correction

`UnknownJobs` explicitly names jobs without a usable cost envelope. Their
admission does not invent a zero bound: it creates no hold and adds a durable
unbounded-cost event. The model keeps every event; production drops
one only once its reservation is not held and a week has passed since it
was recorded and since the last check that saw the reservation held
(`tools/agents/admission_reservations.py:EVENT_RETENTION`). So
`UnboundedReported` checks that each event is created, not how long it is
kept. `MissingCostDoesNotRefuse` checks that the accounting
mechanism has not disabled otherwise-fit unknown-cost launches.
`UnboundedReported` requires an event for every such launch, including in a
zero-length window. The former refusal mutation fails immediately:

```capture=docs/plan/notes/f941-admission-service/captures/missing-cost-model-red.log
Error: Invariant MissingCostDoesNotRefuse is violated by the initial state:
```

Known-cost cells retain unconditional `CeilingSafe`. Unknown-cost cells
instead check `ConditionalCeilingSafe`: an admitted unbounded job can exceed
the quota, so pretending to prove otherwise would silently turn a missing
measurement into a zero-cost assumption. Its uncertainty is reported, not
made an admission refusal. This explicit tradeoff is Main 376's ruling;
neither these cells nor the CLI correction completes the online P1/P2 policy.

## Measured coverage (`admission_meter_coverage.tla`)

F949: a completed charge may be released before its reset, but only on a
pool whose cited calibration bounds the meter's lag
(`config/meter_coverage.json`, `admission.py measure`). The model charges
each job's cost at launch (`Launch` keeps meter plus held charges plus the
cost under the ceiling), records its completion (`Complete`) and, on a
meter reading (`ReadMeter`), releases the charges of jobs completed at
least `Lag` ticks before; the environment assumption is that the meter
then counts their spend. Without a measurement (`Measured = FALSE`)
nothing is released. `CeilingSafe` bounds the jobs' total spend by the
ceiling, `ReleaseSafe` releases only covered jobs, `UncertainHeld` holds
every charge of an unmeasured pool, and `TypeOK` types the state. The
cells are `MC_admission_meter_coverage.cfg` (measured) and `_unknown`,
three jobs of cost 2 at ceiling 4, so a release ahead of the meter would
let the jobs spend 6 and fail `CeilingSafe`; both pass:

```capture=docs/plan/notes/f941-admission-service/captures/meter-coverage-three-jobs-green.log
tlc_test: PASS: no error found
== admission_meter_coverage_unknown_test
```

With two jobs, the first job's meter reading and its own hold would count
its spend twice: the witness `NoLaunchAfterRelease` must be violated,
showing a second job launching only after the first's release:

```capture=docs/plan/notes/f941-admission-service/captures/meter-relaunch-witness.log
Error: Invariant NoLaunchAfterRelease is violated.
```

The known bug `trust-completion` releases a charge at completion, before
the lag has passed. With three jobs of cost 2 under a ceiling of 4, the
release at meter 0 lets the other two launch, and six points are charged
against the ceiling of 4, so the cell fails `CeilingSafe`:

```capture=docs/plan/notes/f941-admission-service/captures/meter-trust-completion-counterexample.log
Error: Invariant CeilingSafe is violated.
```

The safety this gives is conditional on the measured bound holding; the
model does not treat a calibration as a provider guarantee, and it has no
window reset (the ledger model above has).
