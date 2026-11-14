# F892 admission-placement model: step report

## Scope

Model and fixtures only. Production admission and `quota-reading-age` are
unchanged. Definitions are in `formal/README-admission-placement.md`.
Results below are bounded checks, not a production or unbounded proof.

## Earlier slices, 2026-11-13

Moved from the model README at the reviewer's request. Initial witnesses
cover greedy horizon waste, fixed-burn refusal and an unreserved ceiling
crossing. An initial missing-variable semantic failure gave no property
result. Tooling first found misplaced SPDX headers; these were corrected.
Unretained historical run counts are omitted rather than treated as evidence.

The first lane-29 candidate's recomputed extension set timed out. Storing
and filtering the same set avoided repeated evaluation without reducing
the schedules. An infeasible-workload service property was tautological;
it was replaced with horizon progress, not reported as liveness evidence.

The precedence/surplus properties failed before the next candidate change,
and were committed red first. An earlier action-formula syntax failure
gave no result. `NoExpiringIdle` also failed before its tick guard changed,
but that red run was prose-only: its test and fix were committed together.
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
  reference optimum. The candidate preserves these by construction apart
  from progress; mutation targets supply the discriminatory evidence.
- Isolated planned-policy mutations. Added counterexamples for ignored
  deadlines and missing exempt precedence.
- Renamed the zero-initial-use quantization witness to unreserved launch:
  it never demonstrated rounding or e414fea00's sub-two-point overshoot.

## Verification after the review fixes

The earlier scoped tooling/admission run did not include the full formal
suite or the specification checker. The committed full-suite capture
supersedes those scoped results:

```capture=docs/plan/notes/f892-admission-placement-report/captures/full-formal.log
Executed 25 out of 683 tests: 683 tests pass.
```

This run includes all admission targets and `spec_check_test`, with Bazel's
per-target cached/executed lines retained. It ran on 2026-11-13 in lane-29;
the capture records cwd, command, date and exit status. A final rerun after
the non-blocking review clarifications is recorded separately below.

An earlier combined run timed out in the two surplus fixtures, giving no
property answer there. Initializing immutable `bestPlan` and `bestIntent`
score caches avoids recomputing the same maximum inside each set filter.
The rerun retained all schedules, bounds, properties and short timeouts;
both focused surplus checks and then the complete admission run passed.

`bash .github/ci/commit_subjects.sh origin/main..HEAD` passed after the
message-only rebase. `git diff 9345e33dd 45999e6d5` was empty, confirming
the old tip's tree was preserved. Staged whitespace checks passed.

## Style-review evidence and specification coverage

The pre-fix `//formal/spec_check:spec_check_test` run failed. The detailed
checker findings were not retained; the capture preserves only the Bazel
failure summary. It is archived without recreating the missing output:

```capture=docs/plan/notes/f892-admission-placement-report/captures/spec-check-red.log
Executed 1 out of 1 test: 1 fails locally.
```

`MC_admission_placement.tla` now extends the model directly. Each cfg names
the original inherited properties and substitutes the same fixture
operators for the model constants. This preserves the checked model while
making property reachability and variable frames visible to `spec_check`;
no checker suppression or test removal was used. Action-violation strings
lose the old `model!` qualification because the named instance is gone.

The cfg diff from `4d9bdd952` to `45999e6d5` was inspected: all prior
invariants and temporal checks are retained in the seven edited positive
cfgs; only action checks were added. No `Weakens` trailer is needed.
The present cfg edits likewise retain every check.

The original detailed red logs were not all retained. Historical-tree
reruns in `.review/tmp/opencode/f892-evidence` recover authentic evidence,
not a claim to have recovered the original run. Captures include revision,
command, cwd, date and exit status. Cached results are explicitly identified
by Bazel; their TLC logs retain their original timestamps and paths.

At `428236286`, the historical greedy and then-named quantization witnesses
are accepted by the expected-counterexample harness because TLC rejects them:

```capture=docs/plan/notes/f892-admission-placement-report/captures/historical-initial-witnesses.log
Error: Invariant NoAvoidableWaste is violated.
```

```capture=docs/plan/notes/f892-admission-placement-report/captures/historical-initial-witnesses.log
Error: Invariant CeilingSafe is violated.
```

At red-first `4d9bdd952`, the precedence and surplus candidate targets fail
before the dispatch/tick change in `45999e6d5`:

```capture=docs/plan/notes/f892-admission-placement-report/captures/historical-precedence-tlc.log
Error: Action property model!ClassPrecedence is violated.
```

```capture=docs/plan/notes/f892-admission-placement-report/captures/historical-precedence-tlc.log
Error: Action property model!SurplusAware is violated.
```

The corresponding per-target Bazel results and exit status are in
`captures/historical-precedence-red.log`. The idle red was not committed
separately at the time; that limitation remains recorded above.

The historical idle mutation at `45999e6d5` retains the rejected tick:

```capture=docs/plan/notes/f892-admission-placement-report/captures/historical-idle-mutation.log
Error: Action property model!NoExpiringIdle is violated.
```

The later red-first staggered fixture at `1eb62a76c` reproduces the missing
future-class protection before the lexicographic objective change:

```capture=docs/plan/notes/f892-admission-placement-report/captures/historical-staggered-red.log
Error: Invariant HighClassOutcome is violated.
```

Production deferrals are covered explicitly by F892 (durations, demand
envelope, online surplus policy with liveness, and trace correspondence),
F893 (concurrent reservations/cost uncertainty), and F894 (reading age and
coverage). Trigger syntax is now `now` or `closed:F892`; the review-cost
observations identify Main's message, date and shared-pool environment.
F888 stays until production inheritance lands. Presubmit and Hamming's
deciding review remain required; no production change is authorized.

The non-blocking Opus remarks are folded into this tree: README evidence
claims distinguish oracle construction from mutation detection; the
`ReferenceOptimal(score)` helper is now used by `Init` with its cached
score instead of duplicating its set comprehension. `Utility` explains
raw completion class versus inherited service/exempt rank. The complete-
schedule condition now says admissible for planned policies; the stale
unused-capacity comment above actual outcomes is replaced. No scheduling
objective, constraints, mutation flags, fixture values or checks changed.

## Round-1 fact findings checked against the current tree

- The old quantization fixture was feasible through later local service.
  The current unreserved fixture disables local slots for the whole
  horizon (`MC_admission_placement.tla:S`); that distinct fixture is
  infeasible. The README distinguishes them, rather than retaining the
  false old impossibility claim.
- `CeilingSafe` says at most, matching `<=`. `BoundedWait` is described as
  a check of launches (`Done`), not a separate completion event. The
  one-slot completion interpretation of strict schedule bounds is explicit.
- F892 and the README describe greedy placement as fixed local-before-quota
  order, not numerical cheapest-headroom comparison.
- F894 now asks to audit reading coverage. F712 is cited only for unused
  Cloudflare daily capacity, not for missing readings across four pools.
- Historical TLC captures above demonstrate the old `model!` action names.
  The `EXTENDS` wrapper deliberately changes these names; the current
  action-log capture and exact-violation tests check their unqualified form.

The five earlier message rewrites quote captured TLC errors and the first
counterexample lines under `Failing first`, omit unsupported old counts,
and label historical reruns explicitly. Foreground confirmation is captured
separately; the earlier complete `full-formal.log` remains valid.

Final foreground confirmation on the folded model:

```capture=docs/plan/notes/f892-admission-placement-report/captures/full-formal-confirmed.log
Executed 1 out of 683 tests: 683 tests pass.
```

All other targets were cached; the capture preserves Bazel's per-target
lines and exit status. The real TLC logs confirm the current action names:

```capture=docs/plan/notes/f892-admission-placement-report/captures/current-action-violations.log
Error: Action property ClassPrecedence is violated.
```

```capture=docs/plan/notes/f892-admission-placement-report/captures/current-action-violations.log
Error: Action property SurplusAware is violated.
```

```capture=docs/plan/notes/f892-admission-placement-report/captures/current-action-violations.log
Error: Action property NoExpiringIdle is violated.
```

The first foreground fast-tooling run rejected the captures' header
syntax: the metadata was present, but not in `command:/cwd:/exit:/date:`
form before `---`. Canonical headers were generated from the already
captured metadata and added without changing any captured body line.
That failed run is retained as `fast-tooling-confirmed.log`; final tooling
evidence is `fast-tooling-final.log`.

```capture=docs/plan/notes/f892-admission-placement-report/captures/fast-tooling-final.log
Executed 12 out of 180 tests: 180 tests pass.
```

Coder checklist: current cfg invariant/property sections were compared
with `c229bdc38` and are unchanged. Captured message excerpts were checked
byte-for-byte against their capture files, and body wrapping was checked.
The full formal suite, including specification coverage, and fast tooling
pass. Production files and coverage baselines are untouched. The remaining
gate is deciding review of this new tree and rewritten messages.

## Released round-3 review fold

The production-source comments now cite only path and symbol. The report
no longer claims retained detailed spec-check findings, and the two empty
confirmation stubs were removed. Historical witness names match the
then-named quantization target. The initial-model and class-outcome commit
messages receive terminology and sentence corrections only; their trees
are preserved. No model expression, fixture, configuration or check changed.

Validation after the comment-only model edit:

```capture=docs/plan/notes/f892-admission-placement-report/captures/round3-formal.log
Executed 25 out of 683 tests: 683 tests pass.
```

Fast-tooling evidence for this fold is in `captures/round3-tooling.log`.
F892 is not yet landed. Production work remains held until deciding review
and landing, then follows Main's bounded-wait/inheritance/exempt-accounting
slice before placement/surplus. e414fea00 remains held until modeled.

Delegated: none; no delegation lane assigned.
