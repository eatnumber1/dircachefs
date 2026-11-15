# P1/P2 quota intent reference

Main message 370, relaying russ on 2026-11-14, replaces class-wide wait
promises with conservation (P1) and preferred work under scarcity (P2).
`admission_quota_reference.tla` is an exhaustive finite intent oracle for
that change, not a production scheduling algorithm or an online proof.

## Physical schedules before admission policy

`Feasible` enumerates schedules using arrivals, eligible routes, complete
prerequisite chains, positive service durations, slot occupancy and quota
costs. Every pool has the same quota model. `WindowLength` is a natural
number; positive windows replenish at their period boundaries. A zero
window supplies an instantaneous opportunity at each modeled instant;
launch microsteps consume it before time advances. No division by zero,
special paid/free admission class, fixed class share, age promotion or chosen
wait constant is used. Main 386 reads reservations derived from queued
dependency funding, described below, as not a reserved share (which russ's
goals, relayed in Main 370, rule out); the earlier blanket prohibition in
this README was broader than those goals.

Costs are charged at launch to every pool in `Draws(job, route)`, including
prerequisites. The default is the singleton route; a model drawing both a
weekly and monthly meter charges both, not one alternative meter.
Dependencies can cross pools. The reference can move flexible work to
another eligible pool so that pinned work also fits; it does not prove
each pool's feasibility independently and assume the results coexist.
Priority belongs to job inputs. The three-rank `Priority` input is the
temporary bridge from the existing class table, not a permanent priority
assignment to coordinator identities; F948 replaces that bridge.
`EffectivePriority` propagates pending work's priority backward through
the dependency closure, and dispatch records it (`DispatchPriority`).
`PriorityInherited` checks each record against `InheritedPriority`, its
own derivation, which walks up from the job through the jobs that depend
on it rather than down from each owner; the dependency reference's cells
replace it with `ReachableInheritedPriority`, which skips unreachable
workers as `DependencyPriority` does. The known bug `no-inherit` dispatches
a job at its own priority and must fail it:

```capture=docs/plan/notes/f941-admission-service/captures/quota-no-inherit-counterexample.log
Error: Action property PriorityInherited is violated.
```

## Independent outcome properties

`P1Conservation` checks at the bounded horizon that no physically feasible
alternative spends at least as much in **every** pool/window and strictly
more in one. The comparison allows rearranging prerequisite chains and
alternative routes. Thus an admission refusal is not its own justification
for waste, and satisfying independent per-pool tests is insufficient.

This is a Pareto conservation oracle: it catches avoidable unused capacity
without resolving tradeoffs that require spending less in one window to
spend more in another. It is not yet an equivalence proof for russ's full
P1 statement. In particular, an earliest-expiry order between conflicting
window claims still needs an explicit objective and checks rather than
being inferred from this partial order.

`P2ScarcityOrder` selects lexicographically preferred job counts by input
priority among conserving schedules. Each requested job is counted once;
its prerequisites must physically fit to obtain that job's value.
This ranking interpretation is explicit: it is not a throughput reward
that permits many lower-priority jobs to defeat one higher-priority job.
There is no promise that every unrelated low-priority job starts.

Within one priority, the work with the least left to land comes first
(F970). `Stage(job)`, 1 to 5 with 1 the nearest landing, is a second digit
under the priority: the exponent is `(3 - P) * 5 + (5 - Stage)` (Main), so
a stage orders work of one priority and never outranks a priority. The
default puts every job at stage 1; a fixture overrides the operator, as it
does `Draws`. The power is that digit's rank among the digits the jobs
have, which orders alike and keeps TLC within its integers: with the digit
itself as the power, `admission_dependency_reference_test` stops on "Overflow
when computing 6^14"
(`docs/plan/notes/f970-stage-utility/captures/stage-power-overflow.log`). The
`_stage` cell has room for two of
three jobs: an urgent job of priority 2 at stage 5, and two of priority 3
at stages 1 and 4. Its own check `NearerLandingFirst`, which does not read
`Utility`, failed on the priority-only utility:

```capture=docs/plan/notes/f970-stage-utility/captures/stage-red.log
Error: Invariant NearerLandingFirst is violated.
```

The known bug `ignore-stage` ranks by priority alone and must fail
`P2ScarcityOrder` in that cell.

The reference keeps an optimal feasible plan while replaying launches and
ticks; `PhysicalSafety` checks the reconstructed actual prefix. Choosing
that plan uses future input arrivals, so preserving reference membership
by construction is not evidence that production can compute it online.
Production needs a stated demand envelope and explicit accounting for
unannounced arrivals and envelope breaches, not oracle access to the future.

## Checked cells and genuine failures

Fixtures exercise a cross-pool coordinator/worker chain, an arrival in a
replenished window, zero and unit-length windows, alternative eligible
routes with pinned work, and a scarce pool choosing higher-priority work.
All fixture numbers are abstract slots and points, not production defaults.

Before marking the mutation expected, withholding lower-priority work
despite usable quota failed:

```capture=docs/plan/notes/f941-admission-service/captures/quota-reference-red-test.log
Error: Invariant P1Conservation is violated.
```

Independently, ignoring priorities while conserving scarce quota failed:

```capture=docs/plan/notes/f941-admission-service/captures/quota-priority-red-test.log
Error: Invariant P2ScarcityOrder is violated.
```

These bounded cells distinguish P1 from P2; they are not a machine-checked
unbounded theorem over all arrivals, windows or physical cost processes.
Consumption throughout service, rather than at launch, remains an explicit
production-correspondence obligation for instantaneous quota streams.

## Dependency-derived funding and joint supply (Main 385-387)

`admission_dependency_reference.tla` extends this finite oracle with a worker
model that draws on multiple pools, and the coordinator turns needed to use
its supply. `JointSpent` is independent of the base admission predicates.
The original singleton-route reference failed `JointPhysicalSafety` by
launching a worker whose co-drawn longer-window pool was depleted:

```capture=docs/plan/notes/f941-admission-service/captures/dependency-joint-red-detail.log
Error: Invariant JointPhysicalSafety is violated.
```

`SupplyPlans` checks one joint worker schedule against every co-drawn pool's
own epochs and slot constraints. It does not add the apparent supplies of
separate meters. Its worker-supply oracle deliberately omits coordinator
resources: otherwise exhausting the coordinator would conceal stranded
worker supply. It still obeys worker arrivals and the fixture's opportunity
deadlines. The maximum spendable supply before the coordinator resets thus
reflects the limiting co-drawn quota and every replenishment before that
reset. A depleted longer meter yields no worker claim or reservation even
when a shorter meter still has quota.

`ReservedCoordinatorPoints` is that supply's additional funding requirement
times the input `CoordinatorPointsPerUnit`. Already-funded work can use the
same supply: among maximal joint-spend plans the oracle counts the minimum
additional funding, not a second reservation for interchangeable work.
`ReservationMatchesJointSupply`, `ReservationFits` and
`NoReserveAfterHorizon` check the derived amount as funding is consumed and
opportunities are spent or expire. `NoUnreachableClaim` rejects phantom
claims and reservations from co-drawn-blocked supply. `DependencyBreaches`
names both pools and the stranded points; `StrandingIsReported` and
`NoFalseStranding` check its accounting. `PriorityInherited` remains the
prerequisite-rank property; current-window claims carry the worker rank and
expiry. A zero-window claim cannot cross ticks, but its future service can
require advance coordinator funding (`FutureSupplyNeedsFunding`).

The extension also filters priority donors through the same joint supply
oracle (`DependencyPriority`). Suppressing claim objects alone was not enough:
the base closure-only inheritance still donated blocked workers' rank.
`NoUnreachableInheritance` failed in the depleted-pool initial state before
that filter; its red is `dependency-inheritance-red-detail.log`. This changes
only the extension's overridden priority calculation, not the older fixtures'
default closure model.

Four single-slot cells check instantaneous supply, two replenishing
shorter windows, a binding longer-window cap, and a depleted longer-window
cap. The
`greedy-coordinator` mutation spends coordinator quota on unrelated work and
must fail `P1Conservation`; the `short-only` mutation must fail
`NoUnreachableClaim`. Captures are `dependency-greedy-counterexample.log` and
`dependency-unreachable-counterexample.log` under the F941 notes directory.

Scope: this is an offline finite reference, not the production reservation
algorithm. Each cell has one homogeneous worker-model profile, normalized
unit spend, equal worker rank and one distinct prerequisite turn per worker
unit. Its symbolic ratio equals the fixture coordinator cost; no production
ratio, service rate or numerical reserve was estimated. Shared prerequisites,
competing profiles, unknown arrivals and continuous-time consumption need
broader envelopes. Zero windows are discrete instantaneous service
opportunities, not a claim that every idle instant has runnable demand.

### k-slot and metered leaves (Main 397)

Live worker routes include a pool with several slots (Ollama Pro month,
concurrency 3) and metered pools with no slot limit, bound only by quota.
The fixture's worker pools take `FixtureWorkerSlots`, a worker duration
and the short pool's ceiling as constants. Two cells use them. In the
`_kslot` cell, two slots each hold a worker until the coordinator's end,
with ample quota. In the `_metered` cell, the slots are at least the workers
and the short pool's quota binds.
`ClosedFormSupply` is production's formula
(`tools/agents/admission_dependencies.py:joint_supply`) at time 0, with
nothing used or held: the fewest of the demand, the slots times the starts
each fits before the coordinator pool's end, and each drawn pool's ceiling
over the windows that open before it, over the unit cost. A zero window
bounds nothing unless one unit's cost exceeds its ceiling.
`InitialJointSupply` checks the oracle against it in every cell, at time 0
only, and `FullyFundedAtStart` the reservation it implies. Production also
subtracts the quota used and held, terms no state checks: row F960 checks
the formula in every reachable state. The closed form ignores arrivals, so
it is asserted only in fixtures where they do not bind. The `single-slot`
mutation is production before Main 397: it leaves supply unknown,
reserving nothing, unless the route has one slot. It must fail `ReservationMatchesJointSupply` in both cells:

```capture=docs/plan/notes/f941-admission-service/captures/dependency-single-slot-counterexample.log
Error: Invariant ReservationMatchesJointSupply is violated by the initial state:
```

## Coordinator chains and seat moves (Main 392-393, 398-400)

`admission_chain_reference.tla` funds a dispatch tree of any depth: each
level (in the fixture, `main` as Main over `top` as Brooks over `sub` as a
sub-foreman over the workers) pays its own measured tokens per dependent
job. A seat is a provider that draws one or more pools: the claude
provider draws its five-hour and week meters at once, and a seat may draw
the workers' own pools. A level pays in every pool its seat draws, at that
pool's rate, at the check. Seat moves and other spend happen between
checks; a check publishes each level's reservation per pool and the
stranded-supply breaches. The oracle `Reachable` enumerates the jobs the
whole chain can run with the live seats (every pool every level draws,
the workers' co-drawn pools, and for a zero-window slot pool its free
slot-seconds over the job duration); the policy computes the same by
division.

`ChainConservation` requires the published reservations to fund every
reachable job at every level; `NoIdleReservation` that no level holds more
than the chain can use, so a level whose measured cost is zero holds
nothing; `ReservationFollowsSeat` that a moved seat's reservation is
re-homed (and, through `ChainConservation`, re-priced) at the next check;
`ReservationsFit` that the holds and the reachable workers' own spend fit
every pool, so a chain's holds never refuse its own workers in a pool its
seat shares with them; `StrandingReported` that supply the workers could
reach but the chain cannot is reported, that each reported level and pool
binds, and that every level priced in a binding pool is reported.

Cells: a metered two-level chain, a free top level, a slot pool at the
leaves, Main as the root (`_main`, Main 400), the sub-foreman seated on the
workers' own provider (`_shared`), and the top seat drawing a binding week
meter (`_multi`). Known bugs: `one-hop` (only the workers' own coordinator
reserves) and `rootless` (every level but Main) must fail
`ChainConservation`; `config-seat` (configured, not live, seats) must fail
`ReservationFollowsSeat`; `one-meter` (a seat priced at one of its meters)
and `disjoint` (the workers' cost left out of a pool a seat also draws)
must fail `NoIdleReservation`; `one-breach` (only one of the binding
levels and pools reported) must fail `StrandingReported`, which passed it
before the completeness conjunct (`chain-one-breach-red.log`). Captures
under the F941 notes directory:
`chain-one-hop-counterexample.log`, `chain-config-seat-counterexample.log`,
`chain-one-breach-counterexample.log` and, for `disjoint`, `one-meter` and
`rootless`:

```capture=docs/plan/notes/f941-admission-service/captures/chain-providers-counterexample.log
Error: Invariant ChainConservation is violated.
```

Two witness targets must violate `NeverStranded` and `NeverRehomed`, so the
fixture really strands supply and really re-homes a priced reservation.
The `_main`, `_shared` and `_multi` cells allow one seat move rather than
two: the oracle is evaluated in every state, and two moves over three
levels, three providers or a second meter come within seconds of the short
test timeout or exceed it.

Scope: one window per pool up to the horizon (replenishment and expiry are
the dependency reference's subject), one worker profile, demand known, and
one chain: production funds several chains from the same quota one after
another, in the order the deferred sweep starts their launches, which this
model does not check (row F959).

### Live structure

What the live configuration has, and the cell that covers it
(model-covers-environment):

| Live structure | Source | Cells |
|---|---|---|
| Co-drawn meters: Claude session and week; ChatGPT Plus five-hour and week; OpenCode Go five-hour, week and month; MiniMax five-hour and week | `~/.config/dcfs/pools.toml` (seed `tools/agents/config/pools.toml`) | dependency `_joint`, `_blocked`, `_windows`; chain `_multi` (a seat on two meters), leaf `short` and `week` |
| Zero and replenishing windows | `pools.toml` (`window_seconds`, kinds) | dependency default (zero), `_windows` |
| Worker routes of one slot (Yubaba), three slots (Ollama Pro month) and no slot limit (metered) | `pools.toml` (`concurrency`) | dependency single-slot cells, `_kslot`, `_metered`; chain `_slots` |
| Chain depth: Main over a root foreman over a sub-foreman (Brooks over Gray, Saltzer, Ritchie and Liskov; Hopper over Toueg; Hoare over McKeeman), three levels at most | `docs/plan/efforts/README.md` | chain `_main` (three levels) |
| Several chains funded one after another from shared quota (every chain's root is Main, on Max) | `docs/plan/efforts/README.md`; `admission.chain_funding` | none: a gap, row F959 |
| Seats on the claude provider (Max) and on opencode with openai (ChatGPT Plus), and moves between them; a seat on the workers' own provider | `~/.cache/dcfs/foreman-N.session.json` (read 2026-11-14: foreman-5 to foreman-27; `model` is a Claude model in all but foreman-11 and foreman-23, `openai/gpt-6.1-sol`) | chain cells with moves; `_shared` |

## The pick prices a pool by its loss (F965, Main 431-433)

`admission_pick_loss.tla` is an online pick over this reference: it starts
each ready job on a pool it chooses now, from what has arrived, and the
reference's `P1Conservation` judges the run at the horizon. A pool's loss
is zero when its `Price` is zero (free capacity) or when its room is
surplus, more than the pending work eligible for it could spend; otherwise
it is the pool's price. The pick considers only `Candidates`, the pools
admission would admit the job to now, and takes, in order:

1. the least loss;
2. a pool with zero loss and a free slot, before queueing behind a busy one;
3. the window that ends first (EDF).

Step 4 (the shortest measured service time) and step 5 (a stable order
that makes the choice deterministic) have no input in the model: it leaves
their ties to every choice, so TLC checks each order. Steps 3 and 4 are
separate so that russ may swap them (Main 432). Chain order is no step:
"once a model meets Knuth's bar, it is considered equally to all others
that met the bar" (russ's words, relayed in Main 433).

Time passes only when the pick can start nothing, so a job waits only by
the pick's choice. The two cells (`MC_admission_pick_loss.cfg` and its
`_expiry` cell) pass `PhysicalSafety`, `P1Conservation` and
`P2ScarcityOrder`. Each known bug fails `P1Conservation`. Production's pick
before F965 (`expected-cost`, `known_bugs/admission_pick_expected_cost.cfg`)
takes the pool of least expected cost and waits for its slot, so job "a"
holds the free slot past the horizon while job "b" queues behind it and
the paid window's surplus goes unspent (Main 431's red):

```capture=docs/plan/notes/f965-pick-by-loss/captures/pick-expected-cost-counterexample.log
Error: Invariant P1Conservation is violated.
```

Dropping step 2 (`ignore-busy`) queues on the busy free slot, whose window
ends first, while the paid pool's zero-loss capacity is free:

```capture=docs/plan/notes/f965-pick-by-loss/captures/pick-ignore-busy-counterexample.log
Error: Invariant P1Conservation is violated.
```

Dropping step 3 (`ignore-expiry`) lets job "early" spend the long window,
which job "late" alone can use, while the short window expires unspent:

```capture=docs/plan/notes/f965-pick-by-loss/captures/pick-ignore-expiry-counterexample.log
Error: Invariant P1Conservation is violated.
```

The surplus is judged from the work that has arrived, as admission can
judge it; a pool whose room later arrivals would have spent is still paid
for when they come. The model has one price per pool, not an unknown one:
production reads an unmeasured price as unknown, never as a reason to stop
comparing (row F965), which the model does not check.
