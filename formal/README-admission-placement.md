# Admission placement over time

First model slice for F892. Production admission is unchanged; the pending
quantization change e414fea00 must not land on this slice's evidence alone.
That commit is preserved on `quota-reading-age` in lane-29, but its exact
algorithm has not yet been modeled. The production
code read for the first draft was `origin/main:tools/agents/admission.py`,
`budget_refusal`, `burn_rate` and `admit_model` (2026-11-13).

## Intent and assumptions

Use perishable capacity for eligible work without starving lower classes or
crossing pool ceilings. Pools have their own periods, slot capacities and
cost units. Rate capacity expires each slot; a quota renews at its period
boundary; a credit's final expiry is the horizon. The horizon must cover the
furthest relevant expiry/reset, not just the current dispatch.

The bounded oracle enumerates all schedules under the same arrivals,
eligibility, dependency edges, costs, completion requirements, slot limits
and ceilings. It maximizes completed eligible work. `NoAvoidableWaste`
compares the policy with that value, rather than declaring every empty pool
waste when only one job exists. This is a necessary horizon-utilization
property, not yet a complete ordering of equal-throughput schedules by
surplus consumption or monetary cost.

The first fixture has three one-slot jobs. Two flexible jobs arrive at slot
0. A quota-only job arrives at slot 2. Local service is already busy at slot
0, then has one slot at 1 and 2. The quota has only one unit before reset.
A feasible schedule waits for local service for the flexible work and saves
the quota for the quota-only job. Greedy placement consumes the quota now
and loses a job later. The local busy slot represents already committed
service; it is not idle capacity.

## Properties and limits

- `CeilingSafe`: actual committed cost in every pool period is below its
  ceiling. Observation quantization is separate from actual cost.
- `EventuallyServed`: every job eventually starts, conditional on a feasible
  finite workload. Weak fairness belongs to dispatcher execution, not an
  assumption that the refused admission action eventually becomes enabled.
- `BoundedWait`: service occurs before the job's required completion point.
  `RequiredBy` is an input derived from what the work is needed for, not an
  invented aging constant. The fixture's bound is its three-slot drain
  horizon. Production class-purpose bounds remain to be derived.
- `Inheritance`: a dispatched blocker has the best class among all jobs
  transitively depending on it.
- `NoAvoidableWaste`: horizon throughput is optimal under the physical
  constraints above, including future arrivals.

Current and greedy are counterexample candidates, not fixed policies.
The current candidate has a fixed observed burn and budget over this small
horizon: burn plus estimated job cost exceeds the budget at every call.
That is an abstraction of the refusal, not a claim that the real six-hour
burn stays fixed forever. A recurring arrivals/reset model is still needed
to establish or refute persistent production starvation.

The quantization witness gives a job cost two and a ceiling one. Admission
only sees zero before launch and does not reserve the cost: the ceiling can
be crossed before another reading. This checks the optimistic interval's
safety obligation, not the exact algorithm of e414fea00.

Strict class-1/exempt precedence with arbitrary, unlimited arrivals is
incompatible with bounded lower-class waits on a saturated eligible pool.
A proof must state a demand/capacity envelope or age work into the highest
effective priority. Neither an arbitrary wait constant nor a feasibility
assumption secretly excluding exempt work is a solution.

Pending before a production policy: purpose-derived class bounds;
general class-1/exempt precedence beyond the bounded fixtures below;
dependency service durations; concurrent reservations and cost uncertainty;
multiple resets and expiring credits; stale readings and unchanged-reset
Gemini jitter; trace correspondence with production; and a surplus-aware
online policy with positive liveness checks. F888 stays until production
inheritance lands; the model alone does not implement it.

## Running the first witnesses

Through the Bazel gate, run:

```sh
python3 -I tools/agents/bazel_gate.py bazel test --config=agent \
  //formal:known_bug_admission_greedy_test \
  //formal:known_bug_admission_current_test \
  //formal:known_bug_admission_quantization_test
```

These targets pass only when TLC finds the exact named counterexample;
parse errors or absence of the expected violation fail. Results belong in
this note once observed. The full model and production changes still need
Hamming's review; these small witnesses are not an unbounded proof.

Observed 2026-11-13 in lane-14: all three targets passed. Greedy violated
`NoAvoidableWaste` at slot 3 after serving two jobs (10 distinct states
explored before the violation); current's fixed-burn abstraction violated
`EventuallyServed` with all three still queued (4 distinct states); the
unreserved dispatch violated `CeilingSafe` on its first launch (2 states).
Main was notified through `wake_orchestrator.py`; delivery returned zero.
An initial model run failed semantic analysis because the fixture had not
declared the instance's variables; no property result was inferred from it.
Fast tooling and the three witness targets then passed together: 152 test
targets, using `--config=agent --config=fast`. The preceding tooling run
found the new TLA+ files' SPDX headers on line 2; they were moved to line 1.

## Bounded candidate

Main migrated this task to lane-29 on `admission-placement-model`, based on
`origin/main`, and renumbered its follow-ups F892-F894. The unrelated
lane-14 edits and `quota-reading-age` branch are not part of this change.

`admission_placement.tla:CandidateAllows` preserves a set of optimal feasible
schedules compatible with the committed prefix. Launch filters that set by
the chosen job, pool and slot; tick filters out schedules needing an
unstarted job in the slot being left. This permits waiting for local service
instead of consuming quota needed later. The feasible schedules charge
exempt and ordinary work to the same physical ceiling, using exact job cost
as a reservation. An infeasible oversized job is not launched. Burn-based
refusal and quantized observations do not replace that reservation.

`CandidateFirst` selects the best transitive effective class among jobs
that can launch while preserving optimal throughput, then exempt work
(including its blockers) within that class. This is **not** strict priority
over every ready job: feasibility/throughput take precedence. Whether that
ordering meets Main's class-1 intent remains a design question. All future
arrivals are known to this bounded offline reference; no online policy can
generally match a clairvoyant oracle under arbitrary unknown arrivals.
The candidate does not yet rank equal-throughput schedules by expiring
surplus or money. Those limits prevent treating it as the final policy.

Five positive configurations check placement, an impossible oversized job,
transitive inheritance through two blockers, quota renewal every slot,
and exempt-first service under one shared insufficient quota. Feasible
workloads check `EventuallyServed` and `BoundedWait`; infeasible workloads
instead check `HorizonReached` (conditional service would be vacuous).
All check ceiling safety and optimal horizon throughput. The shared fixture
also checks `ExemptFirst`; the old greedy inheritance variant must violate
`Inheritance`. Dependency completion remains one slot after launch.

Run the five `//formal:admission_candidate*_test` targets and
`//formal:known_bug_admission_inheritance_test` alongside the witnesses above.
Observed in lane-29: all nine admission targets passed. Before the candidate
was added, the placement check failed `BoundedWait` and quantization failed
`CeilingSafe`. An initial quantization liveness check was tautological and
gave no result; it was replaced by the nonvacuous horizon-progress check.
The first candidate recomputed feasible extensions deeply enough to time
out; storing and filtering the same extension set as model state let the
check finish, without reducing the schedules or properties checked.
Fast tooling and admission runs passed all 189 targets, including cached
results. Full-repository formal tests, production trace validation,
Hamming review and presubmit have not been run for this slice.
