# Process: how phases are executed

How the phases in `phases/` get done. `/AGENTS.md` holds the rules every
change follows; this file is about orchestration. The original plan's
process (its waves and file ownership table) is in `history.md`.

## Roles

<!-- rules: roles -->
- **Subagents**: one step at a time, as one of the agent types in
  `/docs/plan/orchestrator.md` (each fixes a model and an effort level),
  chosen from the phase's "Owner" line and `execution.md`:
  - Haiku for boilerplate with a precise spec and patterns to copy;
  - Sonnet by default;
  - Opus where subtle invariants live (the write-through protocol,
    identity, crash and failure handling, the TLA+ model).
  A step that fails review twice escalates one tier.
- **russ**: decides open questions, reviews the plan and anything marked
  for russ's review (e.g. the TLA+ model's README), sends anything outside
  the repository (LKML mail, pushes).

## Mechanical first (russ, 2026-10-18)

<!-- rules: mechanical-first -->
<!-- rules: survey-and-name-mechanism -->

## A step, start to finish

<!-- rules: lane-clones -->

<!-- rules: warm-lanes-only -->
<!-- rules: numbered-trusted-lanes -->
<!-- rules: dispatch-prompt -->
3. **Test first.** The agent writes the step's tests, runs them, and
   records them failing on the unchanged code (quoted output), then makes
   them pass.
<!-- rules: agent-report -->
<!-- rules: step-review -->
<!-- rules: moved-names-redecided -->
   Fixes go back to the same agent with `SendMessage` (it keeps its
   context, which is cheaper than a new agent). Steps 5 and 6 describe one
   review and one merge per step; for any step larger than a slice,
   [`rule-reviewed-slices`](/docs/rules/process/reviewed-slices.md) below
   governs both.
<!-- rules: reviewed-slices -->

<!-- rules: test-weakening -->

<!-- rules: review-continuity -->
<!-- rules: russ-gated-files -->
   5. Findings are recorded per slice in `review-findings.tsv`
      ([`rule-track-review-findings`](/docs/rules/process/track-review-findings.md)).

   Until 25.47's focused review passes land, the orchestrator runs the
   three passes as separate dispatches.
<!-- rules: merge-procedure -->

<!-- rules: merge-through-merge-lane -->

<!-- rules: broken-main-blocks-merges -->

7. **Sync-point suites** run in a lane checked out at `main` (already
   built), not in `~/Sources/dircachefs`, whose Bazel server is russ's.

## Docs are code

<!-- rules: docs-are-code -->

## Running tests

<!-- rules: bazel-kvm -->
<!-- rules: no-pipe-bazel -->
<!-- rules: no-bazel-run-fast -->
<!-- rules: no-reset-hard-dirty -->
- Until Phase 6 lands: `bazel test //...` runs everything, about 30
  minutes for the full ext4/xfs/btrfs matrix; `bazel test //dcfs:...` or
  single targets during development; `--config=asan` at the end of each
  phase.
- From Phase 6: `--config=fast` while developing, `--config=presubmit`
  before review, everything (CI) before a phase is marked done. Before a
  merge, `--config=presubmit //...` whole in the lane, through
  `tools/agents/bazel_gate.py`: [broken
  main](/docs/rules/process/broken-main-blocks-merges.md) has the pre-merge
  record `merge_lane` requires.
- From Phase 5, CI must be green on the merged commit (superseded for
  large-tier failures by
  [red CI until ship](/docs/rules/process/red-ci-until-ship.md), russ,
  2026-10-17: "Until we ship, a red CI is not a problem.").
<!-- rules: coverage-baseline -->
<!-- rules: push-points -->

## Sanitizer runs do not block steps (russ, 2026-10-06)

<!-- rules: sanitizers-do-not-block -->

## Parallelism and budget

Bazel admission is always on: the gate has no switch (F214; see
[the rule](/docs/rules/process/parallelism-and-budget.md)).

- Phases run in order; the status table in `README.md` is the source of
  truth. Steps inside a phase may run in parallel only if they touch
  disjoint files.
<!-- rules: parallelism-and-budget -->
<!-- rules: every-bazel-client-through-the-gate -->
<!-- rules: pause-after-three-runs -->
- **No backward compatibility until the first deployment** (russ,
  2026-10-10/11): moved to `docs/design.md`, "Assumptions".
<!-- rules: order-of-work -->
<!-- rules: tests-and-tooling-first -->
<!-- rules: agent-runs-style-checks -->
<!-- rules: style-review-decides -->
<!-- rules: one-review-bar -->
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

## Ready work for freed resources

<!-- rules: resource-ready-work -->

## Standing instructions from russ (as of 2026-10-05)

<!-- rules: stop-on-denial -->
<!-- rules: dont-modify-linux -->
<!-- rules: never-push -->
<!-- rules: confirm-destructive -->
<!-- rules: needs-russ-list -->
<!-- rules: keep-going-when-away -->

## Rules for every agent

What every agent that works a step does, wherever its brief is silent:
<!-- rules: two-failures-stop -->
<!-- rules: report-only-observed -->

<!-- rules: evidence-from-captures -->

<!-- rules: lane-bazel-server-stays -->
<!-- rules: stay-in-lane -->

<!-- rules: worker-readable-scratch -->

<!-- rules: no-direct-test-run -->

<!-- rules: kill-only-your-own -->

<!-- rules: bazel-output-bases -->

<!-- rules: report-design-decisions -->
<!-- rules: foreground-commands -->
<!-- rules: quiet-output -->

## The orchestrator's context is the expensive one (russ, 2026-10-17)

<!-- rules: orchestrator-context -->
<!-- rules: clerk-batches -->
<!-- rules: explore-for-lookups -->
<!-- rules: status-from-known-state -->
<!-- rules: chores-to-subagents -->
<!-- rules: handoff-cites-repo-tools -->

## The foreman is frozen (russ, 2026-10-28)

<!-- rules: foreman-py-freeze -->

## Tests exercise the production path (russ, 2026-10-29)

<!-- rules: cheapest-environment -->
<!-- rules: design-note-path -->
<!-- rules: binary-choice-needed -->
<!-- rules: simplest-design-proves-property -->
<!-- rules: host-acceptance-check -->

## The formal model (russ, 2026-10-29)

<!-- rules: formal-model-everything -->

## Designs start from intent (russ, 2026-10-29)

<!-- rules: design-from-intent -->

## Checks that give no answer (russ, 2026-10-24, 2026-10-30)

<!-- rules: fail-no-answer -->

## Guards for every agent CLI (russ, 2026-11-01)

<!-- rules: guards-for-every-cli -->

## How the orchestrator works with russ

Standing preferences russ gave in conversation, collected here from the
orchestrator's notes (2026-10-18) so that they are in the repository:
<!-- rules: edit-tool-not-scripts -->
<!-- rules: red-ci-until-ship -->
<!-- rules: nonreproducible-failure-ratchet -->
<!-- rules: review-is-bottleneck -->
<!-- rules: principle-settles-question -->
<!-- rules: fix-repeated-mistakes-now -->
<!-- rules: no-trust-gate-bypass -->
<!-- rules: push-notifications -->
<!-- rules: quiet-dashboard -->
<!-- rules: outcome-not-mechanism -->
<!-- rules: no-hurry -->
<!-- rules: descriptive-names -->
<!-- rules: formal-methods-proposals -->
<!-- rules: track-review-findings -->
<!-- rules: effort-per-dispatch -->
<!-- rules: model-choice -->
- Recommended, not a rule (russ, 2026-10-18: "The fresh-agent rule can get
  adopted as a soft recommendation, not a rule. You should be allowed to make
  judgement calls on a case-by-case basis."): prefer a fresh agent with a full
  brief over resuming one whose context is very large (17.2e's implementer
  reached about 450k tokens on 2026-10-18; every resumed turn re-reads it). A
  judgement call case by case.
<!-- rules: coauthor-trailer -->
<!-- rules: borrowed-files-in-full -->

## Timers (russ, 2026-10-17)

<!-- rules: agent-timers -->

## Host installs (russ, 2026-10-24)

<!-- rules: no-host-installs -->

## Research notes (russ, 2026-10-24)

<!-- rules: research-notes-fact-checked -->

## Repository-changing tools (russ, 2026-10-24)

<!-- rules: repository-tools -->

## Questions for russ, and rulings (russ, 2026-10-17)

<!-- rules: questions-and-rulings -->

Recorded user-visible btime divergences under
[behave like the backing](/docs/rules/design/behave-like-backing.md).
The rulings are Main's in the
[btime design](/docs/plan/notes/btime-design-2026-11-02.md), not new rulings
by russ.

| Question | Status | Ruling and reason | End |
|---|---|---|---|
| Omit `STATX_BTIME` through dcfs when the backing reports it? | Answered by Main (R4) | Record the temporary divergence: `dcfs/fuse_ops.cc`'s `MakeFuseOps` sets no `statx` op; serving btime is deferred. | Plan step 25.40, "Support FUSE_STATX" (`docs/plan/phases/25-style-convergence.md`). |
| After 25.40, keep serving the last btime when the backing stops reporting it for a live object, rather than clear it? | Answered by Main (R2) | Keep known identity evidence on omission, as the kernel does for a FUSE inode; see the rule above for the kernel citation. | The object's lifetime; a continuing decision, not ended by 25.40. |

## Rules review (russ, 2026-11-05)

<!-- rules: rules-review -->

## Using Gemini through `agy` (2026-10-16)

russ is on Google AI Pro: the Antigravity quota is part of a paid
subscription, so the aim is to spend all of it before each weekly reset,
responsibly. Facts (local `agy -p "/usage"`, and Google's developer forum;
Google publishes no per-model numbers):
- Pools: the general Gemini pool (weekly and five-hour), Gemini 4 Argon's
  weekly limit, and a Claude-and-GPT pool. Argon's limit may be on top of
  the general pool, not instead of it (russ, 2026-10-16): an Argon job
  spends from both, so watch both and stop at whichever is lower. One Argon
  review took about 9% of Argon's week and 2% of the general pool.
- The Claude-and-GPT pool on Pro is a small baseline, drains much faster,
  and forum reports describe multi-day lockouts once it is empty; it was
  at 0% on 2026-10-16. Paid top-ups ("AI credits") exist.
Guidelines:
1. Read `agy -p "/usage"` before every dispatch and note the figures in
   log.md when a job starts.
What Gemini is good at (2026-10-16, published figures, mostly Google's own,
so treat them as leads): both Argon and 3.8 Flash take about a million
tokens of input, and Argon's long-context retrieval is reported best in
class (GraphWalks 84% at 256K-1M tokens, against Opus 5.5's 67%), so the
whole dcfs tree (dcfs/, the TLA+ models, the guest scripts, the plan) fits
in one Argon prompt. It is also positioned for defensive security work.
Its general coding and agentic scores are weaker than Opus's, and
independent rankings put it below Opus 5.5. So Gemini's work is
whole-repository reading that our Claude subagents, which read excerpts,
do badly: consistency between code, comments, README, design.md and the
plan; duplicate code across the tree; dead code and stale references
(15.11's leftovers are the kind); spec-to-code tracing (every TLA+ action
to its code site and back; every README promise to a test); and security
reading. Not for writing code, nor for subtle protocol judgement.
2. Gemini 3.8 Flash for volume (censuses, surveys, mechanical reading);
   Gemini 4 Argon for medium work (reviews, investigations), about ten jobs
   a week, stopping at 10% of its limit; the general pool down to 5%.
3. Claude and GPT models through agy are fine, and worth using since that
   pool is separate and unspent quota is wasted (russ, 2026-10-16: "Feel
   free to use Claude or GPT models, especially if it's a separate pool.
   Unspent credits are wasted money. Just be cognizant of the limits."):
   its Claude Opus/Sonnet are the same models as our subagents, so it
   takes read-only reviews that would otherwise spend the Claude plan;
   stop at 10% of that pool. Paid top-ups ("AI credits") are still not
   enabled without russ. Measured 2026-10-17: one Opus (high) review of
   a medium diff spent 56% of that pool's week and all of its five-hour
   window, and was cut off before writing anything; the pool cannot carry
   an Opus review. Use it only for small Sonnet jobs; reviews go to Argon.
<!-- rules: agy-write-jobs -->
4a. Cost per job (measured 2026-10-17 from agy's transcripts, which log
   tokens per model call; russ: "Agreed"): a job's cost is roughly its
   number of model calls times its context, since every call re-sends the
   session. The query-plan worker took 355 calls (173 file views, many
   rereading slices; 133 commands), 51.7M cached context tokens and 260k
   output, about 5% of the Gemini week. So a prompt: (1) gives the map
   (files and line ranges) and says to read each file whole, once; (2)
   uses Flash medium for mechanical work, high only where judgement is
   needed; (3) keeps one task per job (a refactor and its test are two
   jobs); (4) prefers the narrow design to a wide refactor. The dispatch
   ledger records each job's calls and token totals from the transcript.
5. Narrow jobs, several of them (russ, 2026-10-17: "The long context is
   good, but be wary of Flash's limitations. Consider using multiple,
   narrowly targeted reviewers."). Give each job the whole tree as
   context but one question: one invariant, one document against the
   code, one directory's dead code. Where Flash breaks down is not
   known (russ: "Maybe it'll work as one big one? idk"), so it is
   measured: once 26.31 has verified the Argon sweep's 35 findings,
   Flash answers the same five questions as one broad job and as five
   narrow ones, and both are scored for precision and recall against
   the verified set. Measured 2026-10-17 (notes/gemini-sweep-2026-10-17.md,
   last section): five narrow Flash jobs found 11 of the 34 verified
   defects, one broad Flash job 4; use narrow jobs for Flash.
6. Vary the effort knob per job, for Gemini and Claude alike (russ,
   2026-10-17), and name the choice in the dispatch:

   | Job | Gemini | Claude subagent |
   |---|---|---|
   | Listing, census, grep-like survey | Flash low | Haiku low |
   | One narrow check (a doc against code, one directory) | Flash medium | Sonnet medium |
   | Verification of findings, an audit | Argon low or Flash high | Sonnet medium |
   | Review needing judgement | Argon medium | Sonnet medium, Opus medium |
   | Protocol, crash safety, a puzzling failure | not Gemini | Opus medium |

   Start a job one notch lower than seems needed and raise it only when
   the answer comes back shallow. The orchestrator's own effort is the
   session's, which russ sets.
   No job runs above medium until a modern screen of that model in that
   role shows the higher effort is warranted, and screens go cheapest
   first: the lowest effort first, a level up only after a fail, and the
   chain carries the lowest level that passed (russ, 2026-11-16: "Any
   models that are set to 'high' effort and have not completed our
   modern screens indicating that 'high' is warranted, have Knuth them
   to medium effort. Make sure Knuth screens at lowest effort first, then
   moves upwards. Again, 'cheapest first'."). This replaces the
   reviewer default of 2026-10-18, Opus high and xhigh for protocol steps.
7. Gemini has no network: a prompt that asks about style tells it to read
   the pinned Google guides in `bazel-bin/third_party/google_styleguide/`
   (`cpp.md`, `python.md`, `shell.md`, `markdown.md`; build them with
   `bazel build //third_party/google_styleguide:guides` first, and name the
   section) and `docs/style.md`, not to recall them.
8. Gemini's findings are treated as leads, not facts: a claim that would
   change the plan is re-verified (12.18 is the precedent: its "not
   usable" verdict was wrong).
<!-- rules: route-before-dispatch -->
<!-- rules: agy-invocation -->
<!-- rules: dont-start-unfinishable -->
<!-- rules: delegate-down -->

## Quota management, Claude and Gemini together (russ, 2026-10-16)

russ: "I'd like you to manage all quota spend, both Gemini and Claude. That
means Claude quota is more important, and you need to make sure we don't run
out of Claude before Gemini. Plan ahead!" and "unspent Claude quota is
wasted money." So both are spent to the end of their weeks, Claude never
first.
<!-- rules: live-quota-readings -->
<!-- rules: pace-claude-quota -->
<!-- rules: readonly-jobs-off-claude -->
- **Spend Gemini to the end of its week too**: if a day's Claude budget is
  used up and Gemini quota remains, queue read-only Gemini work (the
  consistency, duplication, dead-code and spec-tracing sweeps of the
  Gemini section above) rather than leave it idle. If the Claude plan has
  headroom near its reset that would otherwise be lost, pull the next
  writing steps forward.

## Foremen and Main (Main, 2026-11-02)

<!-- rules: escalate-to-main -->
<!-- rules: foreman-names -->
<!-- rules: slice-table -->
<!-- rules: sub-foremen -->
