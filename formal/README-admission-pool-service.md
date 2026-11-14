# Pool dependency service: first litmus

`admission_pool_service.tla` makes the pool-side relationship explicit:
`ClaimJob[pool]` spends that pool's available quota; its `Depends` closure
contains the turns that must complete first. `EligiblePools` and `Cost`
label where each job can run and what it charges. `SharedAccounting`
counts a prerequisite against its own chosen pool, not its worker's pool.
`ClaimPools` carries the worker pool's claim backward through the closure;
`ClaimExpiry` gives a prerequisite the earliest pending claim's expiry.
Class inheritance remains first; expiry breaks ties within a class. No
entitlement, aging promotion or running-turn preemption is added.

## Failing first

The synthetic example has two pools and three jobs. One worker-pool job
needs a coordinator turn on the other pool. An unrelated job can occupy
the coordinator slot long enough that the worker quota expires unused.
All jobs have the same class: this example isolates quota dependencies
from contention between priorities. Pool-blind ordering
fails even though it is locally work-conserving and obeys both ceilings:

```capture=docs/plan/notes/f941-admission-service/captures/pool-dependency-red-test.log
Error: Invariant DependencyConservation is violated.
```

With pool expiry claims inherited by the coordinator, the positive fixture
checks `DependencyConservation`, `SharedAccounting`, `DependenciesComplete`,
`CeilingSafe`, `SlotsSafe` and time progress. The pool-blind counterexample
is retained as an expected violation, not relabeled as conserving.

## Zero and positive window parameters

`WindowLength` accepts every natural number, zero included. No division by
window length is used. A positive window is open until its expiry. A zero
window is a quota opportunity at the current instant: dispatch microsteps
can spend it before time advances; a positive-duration prerequisite cannot
be completed inside that instant. The zero-window fixture has a ready
worker; the positive-window fixture has a cross-pool prerequisite.

The service model charges at launch. If a provider consumes quota throughout
service rather than at launch, consumption increments and newly created
opportunities must be modeled explicitly before using this abstraction as
its conservation proof. In particular, a discrete instant is not evidence
that a production dispatcher has zero wall-clock latency.

## Limits: not the completed slice's conservation theorem

This is a first-window, all-jobs-known-at-zero dependency litmus, not yet
the required online replenishing-window model. `ClaimFeasible` gives a
sufficient serial closure envelope per claim. It does not establish that
all independently feasible claims can be satisfied jointly, nor does it
solve competing alternative eligible routes. Positive TLC configurations
check their concrete fixtures, not a theorem for all parameter values.

The remaining extension must represent repeated windows and arrivals,
jointly feasible quota claims, eligible-route substitution and the actual
consumption events. Conservation must exclude only physically infeasible
spend, not spend that the proposed admission policy happened to refuse.
Main message 370 makes conservation and order under scarcity the goals;
unrelated lower-priority work may wait indefinitely when preferred work
fills its pool. The single-pool persistent-demand counterexample remains
historical evidence against the former wait promise, not a new acceptance
requirement. `admission_quota_reference.tla` adds replenishing windows,
arrivals and jointly feasible alternative routes as an independent finite
P1/P2 oracle; its README states its remaining correspondence limits.
Production accounting and breach reporting must follow the completed
checked model, not this first litmus alone.
