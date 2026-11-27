# Window reservation accounting

Main messages 373-374 establish the reconciliation contract: provider
coverage is uncertain until measured; retain a charge even after
completion, never release it just because a meter reading is newer, void
it at its own window reset, and retain nothing for a zero-length window.
Uncertain holds record provider, reservation, age and owner in the report.
A pool with a cited lag calibration may release a completed charge sooner
(F949; "Measured coverage" below). Since F983 (Main 491) a pool that no
valid coverage entry names releases one at a reading an assumed hour
after completion, not at its reset ("Release after the lag" below); a
charge whose job has not completed is still held to its reset.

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

This model releases nothing on completion: its reservations are held
until reset and all uncertain holds are recorded, active or completed.
Production releases a completed charge after its pool's lag, measured or
assumed, modelled separately below ("Measured coverage" and "Release after
the lag"). The report retains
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
spend twice. Main bounded that artificial scarcity by the charged window,
not by an arbitrary retention interval, until measured provider coverage
could settle a charge sooner; F983 (Main 491) ends it for a completed
charge an assumed hour after completion where no valid coverage entry
names the pool.

## A reset with no reading since

F966 (Main 448): at a reset the meter starts again at zero, and what was
charged since is held in the ledger, so the new window's use is known
before the next reading. `unread` counts the resets since the last
`ReadMeter`, up to 2. `ResetDoesNotRefuse` checks that a known-cost job
that fits is admitted while one reset is unread; `MissingCostDoesNotRefuse`
holds there too. Policy `refuse-expired`, production before F966, refuses
from the first unread reset (`known_bugs/admission_reservation_expired.cfg`).

Two unread resets are a whole window with no reading: the meter is stale,
and `admission.new_window_readings` leaves it as no answer, as it does a
window of unknown length. `StaleMeterRefuses` checks that no job is
admitted then. Policy `admit-stale` is the pre-review model (Hamming, F966
B2), whose boolean `expired` admitted across any number of unread resets
(`known_bugs/admission_reservation_stale.cfg`):

```capture=docs/plan/notes/f966-stale-session-reset/captures/stale-meter-counterexample.log
Error: Invariant StaleMeterRefuses is violated.
```

## A window begun by its first request (F1242)

OpenCode Go's five-hour window begins at its first request and ends five
hours later; until a request begins the next, the meter reports it not
begun, and the dashboard records no row of it. With `Lazy = TRUE` a
window is `begun` by a `Reserve`, ends `WindowLength` ticks later (`age`),
and is then unbegun, at zero, until the next `Reserve`. `ReadMeter` reads
it begun or not (production reads the meter's other windows), so `unread`
counts the window ends since the meter was read at all, and
`StaleMeterRefuses` holds of lazy windows as of any other: a meter unread
for a whole window is no answer, begun or not, as a dead poller or a
failing credential must be. The `Reserve` that begins an unbegun window
restarts its `age` (a `Reserve` on a begun window leaves it), and so puts
off its end and `unread`; `since` counts the ticks since the meter
was read, up to `WindowLength`, and only `ReadMeter` restarts it.
`rowless` counts the window ends since a reading of a begun window, the
last row production keeps.

`UnbegunIsKnown` checks that, while the meter was read less than a window
ago (`since`), an unbegun window admits every known-cost job under the
ceiling, however long ago the last window ended;
`admission.new_window_readings` reads it at zero, resetting a window from
now. `LazyUnreadRefuses` checks that a lazy window of a meter unread for a
window admits nothing, begun or not, as `admission._meter_read_within`
finds, whatever a `Reserve` did to its age: the history has no row of a
window a request began until a reading, so to admission such a window is
unbegun. The cell is `MC_admission_reservation_ledger_lazy.cfg`,
with a ceiling of 4, so that a second job fits a window a first one began;
the witnesses `MC_admission_reservation_ledger_lazy_stale.cfg`,
`MC_admission_reservation_ledger_lazy_unread.cfg` and
`MC_admission_reservation_ledger_lazy_begun.cfg` violate `MeterNeverStale`,
`UnbegunReadWithinAWindow` and `BegunReadWithinAWindow`, so the cell
reaches each stale state and no refusal is vacuous. Policy
`refuse-unbegun`, production before F1242, refuses a window rowless for a
whole window, read or not
(`known_bugs/admission_reservation_unbegun.cfg`, which violates
`UnbegunIsKnown`). The other cells set `Lazy = FALSE`, where `begun` is
always true and `rowless` is `unread`.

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

## Release after the lag (`admission_reservation_release.tla`, F983)

On 2026-11-15 the Claude week had no measured coverage, so every completed
Claude job's charge was held to the window's end, Friday: the meter counted
the jobs' spend and the 38 held charges counted it again (49.03 points
against a meter of 45), and from 04:44 PST every Claude turn was refused for
six hours, Main's subagents included (Main 491). This model adds what the
two above leave out: coordinators whose own turns go through admission,
paused coordinators, and a liveness property.

Each coordinator asks for a turn (`Request`), is admitted when the meter,
every outstanding charge, the quota held for paused coordinators' waiting
turns and the turn's envelope fit the ceiling (`Reserve`, as in
`admission.reserved_decision`), and completes (`Complete`). `Age(t)` is the
bounded lag passing after turn t completed; a meter reading after it counts
t's spend (`ReadMeter`, the environment assumption of the coverage model).
`Release = "hold"` is the rule of 2026-11-15 for a pool with no measured
coverage; `"lag"` releases the aged turns' charges at that reading.
`HoldPaused` holds quota for a paused coordinator's waiting turn, which no
drainer takes. There is one window and no reset: the week outlasts the
incident, so a hold to the reset is a hold forever here.

`CeilingSafe` bounds the admitted spend by the ceiling. `FitTurnAdmitted`
says that a waiting turn of a coordinator that is not paused is admitted,
or stops fitting (the spend so far plus its envelope passes the ceiling)
because other turns spent the room. The cells are two coordinators of
three turns each, an envelope of 2 for a spend of 1 under a ceiling of 5:
`MC_admission_reservation_release.cfg`, and `_paused` with c2 paused and no
quota held for it; both pass. Tonight's rule fails first, the known bug
`hold`: after two turns the meter is 2 and the held charges 4, so a turn
that fits the spend (2 + 2 <= 5) is refused forever:

```capture=docs/plan/notes/f983-release-completed-charges/captures/model-hold-counterexample.log
Error: Temporal properties were violated.
```

The known bug `paused_hold` holds 2 points for paused c2's waiting turn;
c1's third turn fits the spend but not the hold:

```capture=docs/plan/notes/f983-release-completed-charges/captures/model-paused_hold-counterexample.log
Error: Temporal properties were violated.
```

The release is safe only if the lag bound holds: a reading taken the lag
after a turn completed must count that turn's spend. The lag is abstract
here; production's bound is the measured lag where there is one, else
`admission_reservations.UNMEASURED_LAG_SECONDS` (an hour, an assumption:
the Claude meters' lag is not measured).
