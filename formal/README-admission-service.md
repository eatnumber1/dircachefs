# Online bounded service

`admission_service.tla` extends the intent of the landed placement model
with a single shared pool, non-preemptive service durations and online
priority dispatch. It does not enumerate future schedules. `Launch` reads
only arrivals through `now`, completed dependencies, active service and
reserved cost. Placement between pools is deliberately outside this slice.

## Parameter contract

`MaximumClass1Wait`, `MaximumClass2Wait`, `MaximumClass3Wait` and
`MaximumWatcherWait` are arbitrary natural numbers, including zero.
`Purpose` selects the watcher bound before the class default. These are
maximum waits **to start**, not promises of completion. `Duration` is a
positive integral upper bound on each job's service. `MaximumDispatchDelay`
bounds idle time between an available dispatch and its execution. Cost is
charged in full at launch, including exempt work.

All numbers in the `MC_admission_service*.cfg` files are fixture inputs.
Production parameter sources and missing sources are tracked by
[F941](../docs/plan/followups/F941.tsv). In particular, a measured median
cost or an observed run duration is not a worst-case upper bound. The
existing dashboard's nominal refresh period is not by itself a hard bound
on dispatch latency.

## A sufficient demand/capacity envelope

`DemandEnvelope` is a deliberately conservative finite-burst contract:

- The sum of all job costs fits in the pool's ceiling for the period.
- The dependency graph is acyclic. Dependencies arrive no later than the
  jobs they block.
- For each job, the sum of every **other** job's service durations plus
  `Cardinality(Jobs) * MaximumDispatchDelay` is at most its maximum wait.

These conditions depend on inputs, not on whether the candidate succeeds.
They include exempt arrivals and future higher-class arrivals. They do
not describe unrestricted repeated traffic. Applying the contract to an
ongoing system requires a bound on the aggregate work that can run ahead
of each waiting job during its wait interval, not just a bound on the
number of coordinators. Repeated turns are distinct jobs.

## Parametric argument for every finite wait value

The following is an explicit mathematical argument, not a claim that TLC
proved an unbounded theorem. TLC checks the configurations separately.

For `Policy = "online"`, fix any finite values of the four maximum waits
and dispatch delay, any
finite job set, and positive finite durations satisfying `DemandEnvelope`.
Consider a job after its arrival and before its launch.

1. Reservations equal the sum of already launched costs. Because all costs
   fit the ceiling, every remaining job still fits the remaining budget.
   Exemption changes ordering, not that equality.
2. If no job is active, a ready ancestor of the waiting job exists: follow
   its uncompleted dependencies in the finite acyclic graph. All those
   dependencies have already arrived. Therefore the dispatcher cannot
   advance time with no eligible work merely because the owner is blocked.
3. Every elapsed service tick while this job waits belongs to a different
   job. Each other job launches at most once and contributes at most its
   duration. Induction on service ticks bounds their sum by the sum of the
   other jobs' durations; later arrivals cannot exceed that sum.
4. Each idle dispatch gap contributes at most `MaximumDispatchDelay`
   ticks. There can be at most `Cardinality(Jobs)` such gaps before this
   job's launch, including its own dispatch gap. This follows by induction
   on launches: a gap ends in a distinct job launch, and `Tick` cannot pass
   the gap's limit while eligible work waits.
5. Thus the job's wait cannot exceed the envelope's service-plus-dispatch
   sum, which is at most its configured maximum wait. This is precisely
   `BoundedWait`'s start-by-bound interpretation. Weak fairness of `Next`
   excludes infinite stuttering instead of taking an enabled transition;
   `HorizonReached` separately detects a finite-model dispatcher stall.

No step chooses a numerical maximum wait or assumes a positive lower bound
on it. The zero case is possible when no other service or dispatch delay
can precede the job; an incompatible zero bound fails the input envelope.
Unrestricted high-class traffic, exhausted quota, unbounded service or
unbounded dispatch delay do not satisfy the theorem's hypotheses.

`ClassPrecedence` retains class-first service with inheritance through the
full dependency graph. Wait bounds do not promote a lower-class job over
ready, reservable class-1 work. The envelope, not an aging promotion, makes
that compatible with finite lower-class waits.

## Configurations and counterexamples

Positive configurations cover immediate dispatch at a zero bound,
single-slot, multi-tick dependency service competing with unrelated class-2
work, bounded dispatch delay, and an arriving class-1 job. The shared-capacity
configuration is intentionally outside the complete-demand envelope:
ceiling safety and shared accounting still apply, but not full service, so
it does not check `BoundedWait`, which would hold vacuously there.

The `fixed-burn` variant retains refusal despite physically available
capacity and violates `BoundedWait`. The `no-inheritance` variant uses raw
classes for dispatch and violates the fixed-intent `ClassPrecedence`.
`uncharged-exempt` omits exempt reservations and violates `CeilingSafe`.
`unbounded-service` lets the first active turn run forever despite its
declared duration; `BoundedWait` rejects it even though quota is available.
Their counterexamples, under the F941 notes' `captures/`:

```capture=docs/plan/notes/f941-admission-service/captures/service-inheritance-counterexample.log
Error: Action property ClassPrecedence is violated.
```

```capture=docs/plan/notes/f941-admission-service/captures/service-exempt-counterexample.log
Error: Invariant CeilingSafe is violated.
```

```capture=docs/plan/notes/f941-admission-service/captures/service-unbounded-counterexample.log
Error: Invariant BoundedWait is violated.
```
Every positive configuration checks time progress; a stopped dispatcher
is not evidence of bounded service.

## Production correspondence still required

The production regressions were added before production implementation.
They expose loss of inherited identity when a blocker sends another
blocking request, omission of the original inbox age from admission, and
an exempt launch whose supplied cost bound does not fit shared headroom.
The implementation must also account for concurrent outstanding launches;
a pure predicate against the last meter alone is not a reservation ledger.

The parameter proof does not manufacture production cost or duration
bounds: production charges an explicit envelope or a measured whole-job
maximum, never an estimate. `tools/agents/foreman_session.py:Turn` runs a
backend turn without enforcing a maximum service duration. Main message 369
permits only a conditional production guarantee in this slice: record and
report service, demand and dispatch breaches with bound, excess and turn/job
owner; do not preempt a running turn. F946 tracks resumable service and
preemption for a separate model before code. These are not optional proof
details.

The operational blocker is therefore structural, not a request to invent
wait numbers: a declaration of finite service cannot bound an uncapped
running CLI. Either service must actually obey a finite work contract, or
the operational wait guarantee must explicitly be conditional on that
external contract. A finite observer interval is likewise not proof that
the observer completes on time. No new production exception or preemption
policy is silently introduced by this model.

## Required cross-pool extension and persistent-demand gap

Main messages 367-369 require one quota model, windows including zero, with
conservation over eligible pools and their dependencies. This single-pool
model does **not** yet establish that property. Job-to-job inheritance does
not by itself express that spending a worker pool needs a coordinator turn
on a different pool. The extension must carry available spend and expiry
claims backward to that prerequisite, charging each job's own pool.

`MC_admission_persistent.tla:PersistentClass1DemandServed` is an explicitly
failing assertion for a finite prefix of continuous class-1 saturation:
each service slot receives another class-1 job while a class-3 watcher
waits. `PersistentDemandExcluded` checks that the finite-burst envelope
excludes this workload. Its expected counterexample names the gap instead
of silently using the conditional theorem to claim watcher liveness.
The fixture bound is in abstract slots, not seconds or a production default.
Main message 370 closes that question: unrelated lower-priority work may
wait indefinitely under a pool filled by preferred work. No entitlement
or aging mechanism is wanted. P1 conservation and P2 order under scarcity
replace this class-wide wait promise as top-level production properties;
see `README-admission-quota-reference.md` for the bounded reference update.

The former claim that F515 supplied a watcher wait bound was incorrect.
Its hour originated as Main's idle-flag threshold, not russ's admission
guarantee. No numerical wait defaults follow from it or from the withdrawn
shortest-window premise. Any production wait bound must be derived from
the feasible workload and quota windows.
