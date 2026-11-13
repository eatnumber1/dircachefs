# F892 admission-placement model: step report

## Scope

Model and fixtures only. Production admission and `quota-reading-age` are
unchanged. Definitions are in `formal/README-admission-placement.md`.
Results below are bounded checks, not a production or unbounded proof.

## Earlier slices, 2026-11-13

Moved from the model README at the reviewer's request. The lane-14 slice
recorded greedy horizon waste at slot 3 (two jobs versus three feasible,
10 distinct states), fixed-burn refusal with all work queued (4 states),
and an unreserved ceiling crossing on the first launch (2 states). It
recorded notification through `wake_orchestrator.py` returning zero.
An initial missing-variable semantic failure gave no property result.
The later tooling/witness run recorded 152 passing targets. Tooling had
first found SPDX headers on line 2; moving them to line 1 fixed it.

The first lane-29 candidate's recomputed extension set timed out. Storing
and filtering the same set avoided repeated evaluation without reducing
the schedules. An infeasible-workload service property was tautological;
it was replaced with horizon progress, not reported as liveness evidence.

The precedence/surplus properties failed before the next candidate change,
and were committed red first. An earlier action-formula syntax failure
gave no result. `NoExpiringIdle` also failed before its tick guard changed,
but that red run was prose-only: its test and fix were committed together.
The later run passed 197 tooling/admission targets (30 executed, the rest
cached); a subsequent documentation run passed 180 tooling targets.
The BUILD line-length failure was fixed by wrapping. An earlier run with
source-modified-during-execution warnings was not the final evidence.

## Formal review fixes

- Rewrapped all three pre-review commit messages in a message-only rebase;
  their trees are unchanged. The original reviewed tip was `9345e33dd`.
- Added the staggered-arrival fixture before changing the objective.
  `HighClassOutcome` failed on the count-only candidate; the reference now
  prioritizes class/exempt completions lexicographically over the horizon.
- Added an unrelated class-2 competitor to the transitive-inheritance
  fixture. Raw-class scheduling fails the fixed-intent `ClassPrecedence`
  property while the candidate serves the blocker first.
- Added `HorizonOptimal` over the actual `starts`/`routes` schedule and a
  fixed reference set, plus unconditional bounds for jobs required in every
  reference optimum. These supplement, not oversell, guard-shaped checks.
- Isolated planned-policy mutations. Added counterexamples for ignored
  deadlines and missing exempt precedence. Ten focused targets passed.
- Renamed the zero-initial-use quantization witness to unreserved launch:
  it never demonstrated rounding or e414fea00's sub-two-point overshoot.

## Verification after the review fixes

Gated `bazel test --config=agent --config=fast //tools/...` together with
all 12 positive admission targets and all 11 expected-counterexample
admission targets in `formal/BUILD.bazel`: 203 passed, 33 executed and the
remainder cached. The lane-local summary is
`.review/f892-review-final-green.log`. This includes independent final
schedule membership and required-job bounds on every positive fixture.

An earlier combined run timed out in the two surplus fixtures, giving no
property answer there. Initializing immutable `bestPlan` and `bestIntent`
score caches avoids recomputing the same maximum inside each set filter.
The rerun retained all schedules, bounds, properties and short timeouts;
both focused surplus checks and then the complete admission run passed.

`bash .github/ci/commit_subjects.sh origin/main..HEAD` passed after the
message-only rebase. `git diff 9345e33dd 45999e6d5` was empty, confirming
the old tip's tree was preserved. Staged whitespace checks passed.

Production purpose-derived bounds, stale readings, unchanged-reset jitter,
cost uncertainty, production trace correspondence, the full formal suite
and presubmit remain outside this slice. F888 stays until production
inheritance lands. Hamming's deciding review remains required.

Delegated: none; no delegation lane assigned.
