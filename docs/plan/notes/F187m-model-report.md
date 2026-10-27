# Foreman lifecycle model worker report

Branch: `step-F187m`, lane 9. Model author: GPT-6.1 Sol.

## Outcome

The contract, mutants, premise limitations, trace fixtures, target inventory,
projected TLC counterexamples and code citations are in
[`formal/README-foreman.md`](../../../formal/README-foreman.md).
The saved `keep-wip-F187m-r2` formal files were restored and reviewed, then
extended for the additional quota, ack and liveness requirements. No Python
runtime behavior changed. All new model files are committed.

Observed validation:

- Restored safety/admission/checkout tests passed before extension.
- Adding the new liveness property names made `foreman_test` fail before
  implementing them (`.logs/liveness-red.log`).
- All 39 selected formal checks passed: the 36 foreman TLC targets of the
  model commit (40 at the tip, with the four report-identity targets), two
  reused gate admission checks and `formal/spec_check:spec_check_test`.
- The full model checked 163,176 distinct states, depth 28, with every safety
  and liveness property enabled. Its initial five-minute resource allowance
  timed out; the final target uses the established largest resource class and
  long timeout. No property or state-space transition was removed.
- `bazel test --config=fast --config=agent //tools/...`: 90 passed at the
  model commit; 93 at the tip.
  A later rerun caught split Markdown code spans in the target inventory;
  those were joined without changing model behavior or weakening the check.
- `test_first_tool --first=355cf80b --last=6f05720d`: **REJECTED** at the
  model commit, because `formal/MC_foreman.cfg` was not classified as a test
  file. Addendum at the tip (e2197601): the branch now carries the checker
  change (`tools/test_first.cc`, `formal/MC_*.cfg` count as test files, test
  first) and was rebased onto 1a7da1af; test_first_tool on
  `24529b5a..e2197601` is **ACCEPTED**.
- `git diff --check`: clean before the model commit.

## Decisions and boundaries

- A desired contract with falsifiable code-gap mutations, rather than a claim
  that the existing runtime already meets all eight requirements.
- Separate two-contender admission exploration and one full run, rather than
  an unbounded or fully multiplied lane/child/message product.
- Reuse gate admission through an explicit assume/guarantee boundary, rather
  than reproduce its locks or claim synchronized composition was proved.
- Per-action/per-id WF with stable eventual recovery, rather than unexplained
  aggregate fairness. Repeated intermittent recovery would need SF and a
  different environment model.
- Receiver acknowledgment defines delivery, rather than a successful CLI
  exit. Quota resume is local after a fair provider reset, not relayed by Main.
- Fixture replay only, rather than fabricating missing production events.
  Existing run/ledger records cannot supply claim and child ordering or a
  receiver ack. No production C++ exporter/validator is claimed delivered.
  The README lists the precise recorder events needed; finite traces cannot
  establish liveness.

No unbounded git graph, repeated limits, machine/run-owner death, PID reuse
without stable handles, real merge/clerk transactions, exactly-once channel
processing, or full admission product is modeled. These are recorded limits,
not runtime fixes or proof claims.

## Coder checklist

Read `docs/rules/checklist-coder.md` again with the diff and commits present.

1. **Yes, with the host-only exception.** Test declarations preceded the
   model; undefined added liveness properties failed before implementation.
   Formal checks need neither root nor kernel control, as documented by
   `third_party/tlaplus/tlc.bzl`. No test was weakened. Mechanical slice
   classification is separately rejected as recorded above.
2. **Yes.** Read the author/protocol/code/test/process indexes, TLA conventions,
   formal README conventions, gate contract, TLC rule/resource documentation,
   foreman skill and test-first CLI source documentation. References are in
   the model README. No new library/API was introduced.
3. **Yes.** Exact state exploration, with no statistical decision procedure
   added by this slice.
4. **Yes.** No executable timer, sleep or retry loop added. Abstract quota
   time advances only as an explicitly fair provider environment event.
5. **Yes.** Comments explain abstraction, mutation and fairness choices;
   the model names the lifecycle contract and README/code sources.
6. **Yes.** The README and model identify every finite scope as a witness,
   not a deployment bound. Resources use existing documented TLC classes.
7. **Yes.** Git checkout/fetch behavior and subprocess group cleanup were
   inspected. Each mutation names a reachable cause and has a counterexample.
8. **Yes (not applicable).** No Abseil-covered C++ code was written.
9. **Yes.** Passing exploration, individual negative mutations and rejection
   fixtures cover the modeled safety/progress/error cases. No coverage
   baseline changed. Production behavior is not claimed trace-covered.
10. **Yes.** All 90 fast tools checks passed; no warning policy changed.
11. **No for the inherited scaffold's body.** It has the required subject and
    model trailer but no failing-first account. It was supplied by the task
    and was not rewritten. The two new implementation/test commits use the
    accepted `agents: F187:` prefix, explain the failure and carry the model
    trailer. Hook rejections for overlong commit-body lines were corrected
    before committing. The test-first tool's path-classification rejection
    was fixed in the tool (see the addendum above), not bypassed.
12. **Yes.** This report separates observed checks from desired properties,
    states the real alternatives and remaining gaps, and includes delegation.

Delegated: none; no delegation lane was supplied by the task.
