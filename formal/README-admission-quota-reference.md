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
special paid/free admission class, reserved share, age promotion or chosen
wait constant is used.

Costs are charged to the actual route at launch, including prerequisites.
Dependencies can cross pools. The reference can move flexible work to
another eligible pool so that pinned work also fits; it does not prove
each pool's feasibility independently and assume the results coexist.
Priority belongs to job inputs. The three-rank `Priority` input is the
temporary bridge from the existing class table, not a permanent priority
assignment to coordinator identities; F948 replaces that bridge.
`EffectivePriority` propagates pending work's priority backward through
the dependency closure and `PriorityInherited` checks dispatch records.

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
