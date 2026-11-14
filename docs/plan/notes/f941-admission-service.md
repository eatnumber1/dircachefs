# F941 admission service: work record

Scope: the first production fairness slice after landed F892, without
soonest-expiring-pool placement or e414fea00. Allocated by
`f-number allocate`; branch `admission-bounded-wait` starts from current main.

## Failing first

The finite-service model's fixed-burn configuration fails despite a
single job fitting the physical pool:

```capture=docs/plan/notes/f941-admission-service/captures/model-red.log
Error: Invariant BoundedWait is violated.
Error: The behavior up to this point is:
State 1: <Initial predicate>
/\ active = {}
```

Production tests were added before changing production behavior. Separate
excerpts from the captured run show the three missing behaviors:

```capture=docs/plan/notes/f941-admission-service/captures/production-red.log
AssertionError: True is not false
```

```capture=docs/plan/notes/f941-admission-service/captures/production-red.log
AssertionError: 'kleinrock' != 'gray'
```

The same capture records the missing `--queued-at` argument. These failures
are intentional regression evidence, not a claim that production is fixed.

## Model extension

`formal/README-admission-service.md` states the finite-burst envelope and
an explicit parametric mathematical argument for every finite wait value,
including zero when its envelope permits it. The argument is not labelled
as a machine-checked unbounded proof. The model has real multi-slot service,
transitive inheritance, shared exempt reservations, online arrivals and
bounded dispatch gaps. It does not use future arrivals to choose dispatch.

The positive configurations and single-mechanism negative configurations
are checked by the captured `model-green.log` run. Production regressions
are still red at this stage; no production implementation or GATE result
is claimed here.

The extended model also retains an `unbounded-service` counterexample:
the first blocking turn keeps running, so an otherwise feasible finite
wait fails. This checks the necessity of a real service-duration contract,
not just the existence of a parameter named for one.

After adding that counterexample and correcting one split Markdown code
span, the complete formal suite plus the repository-shape check passed:

```capture=docs/plan/notes/f941-admission-service/captures/model-checked.log
Executed 12 out of 700 tests: 700 tests pass.
```

The preceding `model-suite.log` run failed the documentation shape check;
it is retained as a failed run, not passing evidence. The production
regressions remain intentionally red; this is not a production-ready tip.

Parameter sourcing: F515 supplies the watcher one-hour liveness purpose;
other class waits and hard service/cost/dispatch bounds remain unsourced
in F941 rather than invented. The next implementation must preserve
original queue age and reconcile outstanding reservations, not treat
point estimates as hard bounds or reset waiting time on each refusal.

## Operational contract decision

This is not a request to fill in arbitrary wait numbers. Two production
interfaces do not currently supply the model's prerequisites:

- `foreman_session.py:Turn.run` consumes CLI output and waits without a
  maximum service duration. A running CLI can hold the per-session turn
  lock while a dependent request remains queued indefinitely.
- `admission.py:cost_estimate` explicitly produces an estimate, not a cost
  bound. A test of one launch against the latest meter is not an atomic
  reservation for concurrent exempt launches before the next reading.

A draft that only forwarded queue age, inspected the current message mark
and compared an optional cost bound against the meter was not retained as
production implementation. In particular, acknowledgment deletes the mark
and inbox files while a Claude/agy turn may still run, so that approach
would lose inherited identity in the real lifecycle. Passing isolated
tests would not establish the requested outcome.

Before calling the live system bounded, its contract must be explicit:
either enforce finite resumable service/resource quanta, or scope the
operational guarantee to externally satisfied finite service, demand and
dispatch envelopes. No timeout, preemption policy, magic maximum cost,
class promotion or age-based exemption was silently added. The conditional
parametric proof above does not assert those production premises are true.

Delegated: none; no worker jobs started or given a deciding bypass.
