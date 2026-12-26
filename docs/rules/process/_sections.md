# Process: how phases are executed

How the phases in `phases/` get done. `/AGENTS.md` holds the rules every
change follows; this file is about orchestration. The original plan's
process (its waves and file ownership table) is in `history.md`.

## Roles

- **russ**: decides open questions, reviews the plan and anything marked
  for russ's review (e.g. the TLA+ model's README), sends anything outside
  the repository (LKML mail, pushes).

## Mechanical first (russ, 2026-10-18)

<!-- rules: survey-and-name-mechanism -->

## A step, start to finish

<!-- rules: lane-clones -->

<!-- rules: warm-lanes-only -->
<!-- rules: numbered-trusted-lanes -->

3. **Test first.** The agent writes the step's tests, runs them, and
   records them failing on the unchanged code (quoted output), then makes
   them pass.
<!-- rules: moved-names-redecided -->
<!-- rules: test-weakening -->

<!-- rules: merge-through-merge-lane -->

<!-- rules: broken-main-blocks-merges -->

<!-- rules: landing -->

<!-- rules: one-review -->

<!-- rules: little-process -->

## Docs are code

<!-- rules: docs-are-code -->

## Running tests

<!-- rules: bazel-kvm -->
<!-- rules: no-pipe-bazel -->
<!-- rules: no-bazel-run-fast -->
<!-- rules: no-reset-hard-dirty -->
<!-- rules: no-commit-no-verify -->
- Until Phase 6 lands: `bazel test //...` runs everything, about 30
  minutes for the full ext4/xfs/btrfs matrix; `bazel test //dcfs:...` or
  single targets during development; `--config=asan` at the end of each
  phase.
- From Phase 6: `--config=fast` while developing, `--config=presubmit`
  before review, everything (CI) before a phase is marked done. Before a
  merge, `--config=presubmit //...` whole in the lane, through
  `tools/agents/bazel_gate.py`: [broken
  main](/docs/rules/process/broken-main-blocks-merges.md) has what the
  merge requires.
- From Phase 5, CI must be green on the merged commit (superseded for
  large-tier failures by
  [red CI until ship](/docs/rules/process/red-ci-until-ship.md), russ,
  2026-10-17: "Until we ship, a red CI is not a problem.").
<!-- rules: coverage-baseline -->

## Sanitizer runs do not block steps (russ, 2026-10-06)

<!-- rules: sanitizers-do-not-block -->

## Parallelism and budget

The wrapper's disk check is always on: it has no switch (F214; see
[the rule](/docs/rules/process/every-bazel-client-through-the-gate.md)), and
nothing queues (see [the rule](/docs/rules/process/parallelism-and-budget.md)).

- Phases run in order; the status table in `README.md` is the source of
  truth. Steps inside a phase may run in parallel only if they touch
  disjoint files.
<!-- rules: parallelism-and-budget -->
<!-- rules: every-bazel-client-through-the-gate -->
- **No backward compatibility until the first deployment** (russ,
  2026-10-10/11): moved to `docs/design.md`, "Assumptions".
<!-- rules: tests-and-tooling-first -->
- Since 7.1b (2026-10-08) the first Bazel command in an output base
  extracts `@dcfs_llvm` (a streaming extract of the 11.6 GB LLVM release
  to 1.9 GB): 4 CPU minutes, 10-15 minutes of wall on a loaded host. An
  agent's foreground command limit (10 minutes) kills it, and an
  interrupted repository fetch leaves the server wedged until `bazel
  shutdown`, after which the extraction starts over. So the first command
  in a lane after it rebases onto 7.1b (and again onto 7.1c, whose sysroot change re-extracts it) is `bazel fetch --repo=@dcfs_llvm`
  run as a background command (the Bash tool's `run_in_background`, not a
  polling loop), and nothing else runs in that lane until it returns.
- Until Phase 3 lands, the test kernel is built from `~/Sources/linux`
  into `~/.cache/dcfs/kernel-build`; afterwards Bazel fetches and builds
  the pinned release.

## Standing instructions from russ (as of 2026-10-05)

<!-- rules: dont-modify-linux -->
<!-- rules: never-push -->
<!-- rules: confirm-destructive -->
<!-- rules: docker-is-production -->

## Rules for every agent

What every agent that works a step does, wherever its brief is silent:
<!-- rules: two-failures-stop -->
<!-- rules: report-only-observed -->

<!-- rules: chesterton-fence -->

<!-- rules: stay-in-lane -->

<!-- rules: no-direct-test-run -->

<!-- rules: kill-only-your-own -->

<!-- rules: bazel-output-bases -->

<!-- rules: quiet-output -->
<!-- rules: russ-pronouns -->

## Tests exercise the production path (russ, 2026-10-29)

<!-- rules: cheapest-environment -->
<!-- rules: binary-choice-needed -->
<!-- rules: simplest-design-proves-property -->
<!-- rules: host-acceptance-check -->

## The formal model (russ, 2026-10-29)

<!-- rules: formal-model-everything -->

## Designs start from intent (russ, 2026-10-29)

<!-- rules: design-from-intent -->

## Checks that give no answer (russ, 2026-10-24, 2026-10-30)

<!-- rules: fail-no-answer -->

## What russ asked for in conversation

Standing preferences russ gave in conversation, collected here from notes (2026-10-18) so that they are in the repository:
<!-- rules: red-ci-until-ship -->
<!-- rules: check-before-claiming -->
<!-- rules: nonreproducible-failure-ratchet -->
<!-- rules: review-is-bottleneck -->
<!-- rules: principle-settles-question -->
<!-- rules: no-trust-gate-bypass -->
<!-- rules: outcome-not-mechanism -->
<!-- rules: no-hurry -->
<!-- rules: descriptive-names -->
<!-- rules: formal-methods-proposals -->
<!-- rules: model-choice -->
- Recommended, not a rule (russ, 2026-10-18: "The fresh-agent rule can get
  adopted as a soft recommendation, not a rule. You should be allowed to make
  judgement calls on a case-by-case basis."): prefer a fresh agent with a full
  brief over resuming one whose context is very large (17.2e's implementer
  reached about 450k tokens on 2026-10-18; every resumed turn re-reads it). A
  judgement call case by case.
<!-- rules: coauthor-trailer -->


## Host installs (russ, 2026-10-24)

<!-- rules: no-host-installs -->

## Repository-changing tools (russ, 2026-10-24)

<!-- rules: repository-tools -->

## Questions for russ, and rulings (russ, 2026-10-17)

Recorded user-visible btime divergences under
[behave like the backing](/docs/rules/design/behave-like-backing.md).
The rulings are Main's in the
[btime design](/docs/plan/notes/btime-design-2026-11-02.md), not new rulings
by russ.

| Question | Status | Ruling and reason | End |
|---|---|---|---|
| Omit `STATX_BTIME` through dcfs when the backing reports it? | Answered by Main (R4) | Record the temporary divergence: `dcfs/fuse_dispatch.cc` does not dispatch `FUSE_STATX`; serving btime is deferred. | Plan step 25.40, "Support FUSE_STATX" (`docs/plan/phases/25-style-convergence.md`). |
| After 25.40, keep serving the last btime when the backing stops reporting it for a live object, rather than clear it? | Answered by Main (R2) | Keep known identity evidence on omission, as the kernel does for a FUSE inode; see the rule above for the kernel citation. | The object's lifetime; a continuing decision, not ended by 25.40. |
