# Admission placement over time

Bounded reference model for F892. Production admission is unchanged.
e414fea00 is preserved on `quota-reading-age` in lane-29; this model does
not exercise its exact algorithm and must not authorize landing it.
The first draft abstracted `tools/agents/admission.py:budget_refusal`,
`burn_rate` and `admit_model` as they stood on 2026-11-13; F941 deleted the
last two. Production trace correspondence is pending.

## Intent and assumptions

Use perishable capacity for eligible work without starving lower classes
or crossing pool ceilings. Pools have independent cost units, service
slots, ceilings and periods. Rate capacity expires each slot, quota at
reset; nonrenewing credit is represented by a period covering the horizon.
The horizon must cover the relevant resets and expiries.

`admission_placement.tla:AdmissibleSchedules` enumerates physical schedules
under the same arrivals, role eligibility, dependencies, completion bounds,
slot limits and ceilings, imposing instantaneous class/exempt precedence.
`Utility` then orders completions lexicographically: class 1, class 2,
class 3; exempt work precedes ordinary work within each class. Its base is
one greater than the number of jobs, so lower-ranked completions cannot
outweigh one higher-ranked completion. Total completions are determined
by those digits; no additional count tiebreak is necessary.

Future arrivals participate in that objective. Instantaneous precedence
alone would let cheap work exhaust quota before a class-1 job arrives.
The staggered fixture has two class-3 jobs costing one, arriving at slot 0,
and a class-1 job costing two, arriving at slot 1, sharing a quota of two.
The reference serves the class-1 job, not the two lower-class jobs.

`ReferenceOptimal(ReferenceBest)` collects schedules maximizing this
objective under fixed `IntentOrder` and completion bounds, without
candidate mutation flags. `Init` supplies its cached `bestIntent` score
instead of repeatedly computing the same maximum. The candidate walks
an optimal schedule step by step: launch and tick filter its `plans` set.
This is an executable bounded oracle, not a production scheduler proved
to refine one. All future arrivals and exact job costs are known.

The score counts requested completions by raw `Class`, not inherited
service rank: completing each blocker does not earn another class-1
completion. `EffectiveExempt` propagates an exempt job's tie preference to
its blockers within their raw class. Service order still uses inherited
class and exemption; this is distinct from the completion objective.

## Properties and evidence

- `CeilingSafe`: committed cost in every pool period is at most its ceiling.
  Exempt and ordinary jobs are charged to the same pool. Launch reserves
  exact job cost; burn refusal and quantized readings do not replace it.
- `HorizonOptimal`: the actual schedule reconstructed from `starts` and
  `routes` belongs to the reference optimum at the horizon. The immutable
  `ideal` cache excludes mutation flags and is never filtered by dispatch.
  This checks eligibility, dependency order, deadlines and class outcomes,
  not the value of a dispatch guard or its class label.
- `HorizonReached`: time reaches the horizon, preventing the final-outcome
  check from passing merely because the dispatcher stops advancing.
- `RequiredJobBounds`: each job present in **every** reference optimum is
  launched before its required bound, without a whole-workload
  feasibility guard. The intersection is intentional: requiring every job
  present in *some* optimum is impossible when jobs compete for one slot.
- `BoundedWait` checks `Done` (`starts[j] >= 0`) once time reaches each
  job's bound; `EventuallyServed` checks that each job eventually starts.
  Both are conditional on an admissible complete schedule for
  planned policies (a physically feasible complete schedule for legacy
  policies). They say nothing in infeasible fixtures. Required-job bounds
  still check unavoidable exempt or class-1 jobs in the shared, precedence
  and staggered fixtures. Optional equal-ranked jobs have no individual
  service guarantee;
  their achievable class counts are checked at the horizon. An oversized
  job has no service guarantee.
- `NoAvoidableWaste`: a historical name. For planned policies this aliases
  the completed-schedule membership check; legacy policies compare total
  completions with the physical count optimum.

`ClassPrecedence`, `SurplusAware`, `NoExpiringIdle` and the dispatched-class
`Inheritance` label check largely restate candidate guards or assignments.
Their positive runs check definitions, not independent evidence that a
different scheduler meets the intent. The known-bug configurations check
that each diagnostic can reject the corresponding mistake. The outcome
checks compare with fixed intent rather than repeating a launch guard,
but the candidate preserves reference membership and required-job bounds
by construction, apart from progress. Their discriminatory evidence comes
from the mutation targets; positive runs check consistent execution of
the bounded oracle, not an independently implemented scheduler.

`ClassPrecedence` compares launches against physically eligible higher
effective-class work, including transitive blockers; exempt work precedes
ordinary work within the class. `SurplusAware` chooses the soonest-expiring
pool among optimal continuations; `NoExpiringIdle` prevents leaving usable
expiring capacity idle. Neither blindly spends quota needed for later
higher-ranked jobs. Weak fairness applies to dispatcher execution, not to
an assumption that a refused admission eventually becomes enabled.

## Fixtures and mutations

The placement fixture has two flexible jobs at slot 0 and a quota-only job
at slot 2. Local service is already busy at slot 0, then has one slot at 1
and 2. Waiting for local service saves the quota for the quota-only job.
Greedy placement consumes quota now and loses a completion later.
Here `CheapestNow` is a fixed pool order, local before quota, not a
comparison of numerical headroom.

The competing-inheritance fixture adds an unrelated class-2 job ready at
slot 0, sharing one local slot with a class-3 blocker. The class-1 job needs
two transitive blockers first and must finish by slot 3; the unrelated job
may finish by slot 4. `BlockerWins` and the raw-class-order mutation check
inheritance's scheduling effect, not merely its dispatched label.

Other fixtures cover resetting quota, equal-class deadline urgency, all
three classes sharing a pool with required result slots 1/2/3, exempt work
charged to insufficient shared quota, and soonest-expiry ordering with
either pool expiring first. `RequiredBy` describes these fixture purposes;
production purpose-derived class bounds remain outstanding.

The unreserved witness has job cost two, quota ceiling one and zero initial
use. In the current fixture, local has no service slots anywhere in the
horizon, so this job cannot be served safely. The earlier round-1 fixture
allowed local service after slot 0 and was feasible; that earlier fixture
must not be described as impossible.
Its failure does not depend on `Quantum`: it was formerly misnamed
quantization and does not exercise rounding or e414fea00's overshoot.
The current-policy witness fixes burn over the finite horizon; it is a
refusal abstraction, not proof of persistent production starvation.

| Known-bug configuration | Expected violation |
|---|---|
| `admission_greedy.cfg` | `NoAvoidableWaste` |
| `admission_current.cfg` | `EventuallyServed` (temporal violation) |
| `admission_unreserved.cfg` | `CeilingSafe` |
| `admission_inheritance.cfg` | `Inheritance` |
| `admission_throughput.cfg` | `HorizonOptimal` |
| `admission_surplus.cfg` | `SurplusAware` (action violation) |
| `admission_waits.cfg` | `BoundedWait` |
| `admission_idle.cfg` | `NoExpiringIdle` (action violation) |
| `admission_competing.cfg` | `ClassPrecedence` (action violation) |
| `admission_deadline.cfg` | `RequiredJobBounds` |
| `admission_exempt.cfg` | `ExemptFirst` |

Planned variants change one mechanism each: objective (`throughput`), pool
ordering (`no-surplus`), tick guard (`idle-surplus`), inherited rank
(`no-inheritance`), exempt comparison (`no-exempt`), or completion-bound
enforcement (`no-deadline`). Tick and surplus guards remain enabled in the
other planned variants. The deadline fixture has equal-class jobs, so
priority alone cannot hide a missing deadline check.

Greedy/current/unreserved/label-inheritance remain historical whole-policy
abstractions, not single-mechanism mutations. The old `waits` refusal
repeats the current-policy budget abstraction; it does not show rejection
of a scheduler that ignores deadlines. The deadline variant does.

## Running and limits

Run the `//formal:admission_candidate*_test` and
`//formal:known_bug_admission_*_test` targets through
`python3 -I tools/agents/bazel_gate.py bazel test --config=agent`.
Expected-counterexample tests pass only for their named violation, not a
parse error or absence of a violation. Every positive fixture checks
`HorizonOptimal`, `RequiredJobBounds` and nonvacuous `HorizonReached` in
addition to its diagnostics. Run history is in the
[step report](../docs/plan/notes/f892-admission-placement-report.md).

`MC_admission_placement.tla` extends `admission_placement.tla`; its cfgs
substitute fixture constants explicitly and name the inherited properties
directly. This lets `//formal/spec_check:spec_check_test` check the original
definitions' reachability and action frames, not just wrapper aliases.

These are bounded checks of explicit finite fixtures, not an unbounded
liveness proof. There is no separate completion variable: `Done` records
launches. Feasible schedules require `starts[j] < RequiredBy[j]`; with the
one-slot service convention, this represents completion by that bound.
`BoundedWait` itself checks only launch membership, not completion. Costs
are exact.
Unlimited class-1 arrivals are incompatible with bounded lower-class waits
on a saturated eligible pool. Guarantees require a demand/capacity envelope
that includes exempt work, not an arbitrary aging constant.

Production purpose-derived bounds, durations, concurrent reservations and
cost uncertainty, stale readings, unchanged-reset Gemini jitter, arbitrary
resets/credit expiries and production trace correspondence remain pending.
The covering rows are [F892](../docs/plan/followups/F892.tsv) (durations,
demand envelope, online policy, liveness, resets and trace correspondence),
[F893](../docs/plan/followups/F893.tsv) (concurrent reservations and uncertain
costs), and [F894](../docs/plan/followups/F894.tsv) (reading age and coverage).
Presubmit remains outstanding; formal-suite evidence is in the step report.
Hamming's deciding review remains required. F888 stays until production
inheritance lands; no production admission change is authorized here.
