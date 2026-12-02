---
name: dcfs-foreman
description: >-
  Hand a bounded, menial chunk of work (kernel or source surveys, greps
  across trees, doc passes, test boilerplate, warning-fix batches) to the
  model its role chain picks, through tools/agents/foreman.py, instead of
  doing it yourself or calling agy directly. Use when you are an
  orchestrator or a subagent and the work needs labour rather than
  judgement. Claude subagents cannot spawn Claude subagents, so this is how
  they delegate down.
---

# Delegate down with foreman

Foreman has two modes. **Orchestrator mode** (today's default) runs a
worker plus review/fix rounds and leaves a merge-ready branch: a whole step
on Gemini, or on a Claude model (the claude session is the worker and the
fix rounds continue it). **Single mode** (`--single`: one worker session, no
review round; add `--read-only` for plan mode, no git and a saved
`report.md`) is for bounded chunks. Foreman holds the session past agy's
30-minute print timeout, which is why every agy job goes through it.

**Backends.** Foreman drives agy (Gemini) by default and the Claude Code CLI
(`claude`) when asked: `--backend claude`, or just a Claude model name
(`--model haiku`, `sonnet`, `opus`, `claude-...`), with `--effort LEVEL` for
the effort. Pick claude when the work needs a Claude model's judgement and
the maintainer has a Claude subscription to spend that API access does not
reach (the CLI is the only way to spend it); pick agy (a Gemini model name) for
labour a Gemini model does well. That choice is for a whole step; a
bounded chunk runs on the model and backend its role chain picks (step 4,
[delegate down](/docs/rules/process/delegate-down.md)). The claude backend
needs claude CLI 2.1.259 or later and runs read-only jobs in plan mode and
write jobs with `acceptEdits` and a fixed tool allowlist, never
`--dangerously-skip-permissions`. A turn that ends without `JOB-COMPLETE`
fails the run (foreman ends the session so the CLI exits), and calls the CLI
refused are listed in `summary.md` and on stderr: read them, a job that
"succeeded" may not have done what you asked.

**OpenCode backend.** `--backend opencode`, or any `provider/model` name
(`--model opencode-go/claude-haiku-5-5`), spends the OpenCode Go plan or a
free model. Foreman reads the Go windows first and refuses (exit 4, a
deferred launch, below; 2 with `--no-defer`) when
the five-hour or week window is used up or the week is under
`--min-weekly-pct`; a failed run's error goes to `model_chain.py from-error`
and the run is not retried. Models of the anthropic and google providers are
refused. Reviews: `--review-backend opencode` with a `--review-model`
such as `opencode-go/...`. Permissions are a fixed allowlist, and refused
calls are listed in `summary.md` like claude's. Details:
`tools/agents/README.md`, "OpenCode backend".

**Claude in orchestrator mode.** Omit `--single` with a Claude model for a
whole step on the subscription. An agy review of a Claude worker needs
`--review-model` naming a Gemini model (foreman refuses without it); or
pass `--review-backend claude`: a one-shot read-only `claude -p` on
`--review-model` (default haiku), run from the main checkout, which claude
trusts. Use that when the Gemini pool is empty. `--compact-above PERCENT`
(off by default) checks the worker session's context with `/context` after
the worker and before each fix round and sends `/compact` when it is over
that percent of the window; the readings are in `tokens.json` and
`summary.md`. Ledger rows separate backends and requested models.
Reviews restrict tools instead of using plan mode: saved CLI 2.1.302
results for runs 25.148 and 25.140 report Sonnet for Haiku plan-mode
reviews. A probe with CLI 2.1.309 on 2026-10-24
(`claude -p --model haiku --output-format json`) reported Sonnet under
`plan` and Haiku under `dontAsk`.

**History check.** In orchestrator mode foreman also runs
`bash .github/ci/commit_subjects.sh BASE..HEAD` and
`bazel run //tools:test_first_tool -- --first=FIRST --last=HEAD` in the lane
after the worker and after each fix round, since the review rounds judge code
and not history (the 25.83 S2 run could not merge on a first commit that mixed
tests and code and on subjects over 72 columns). A failure goes into the next
fix round with the review's findings, and a history still failing after the
last fix round fails the run; `summary.md` has the verdicts under
`## history check`. So the worker's prompt should already say: a tests-only
first commit, `STEP: ` subjects within 72 columns. Pass `--no-history-check`
for a job that is not a plan step (a probe; its commits have no step prefix).
`--single` and `--read-only` runs never check. Needs Bazel (and `/dev/kvm`)
where foreman runs.

The claude quota guard reads the subscription's all-models weekly meter
(`tools/agents/claude_usage.py`, which needs a `claude` login, and costs no
model call) and refuses, exit 4 (a deferred launch; 2 with
`--no-defer`), when the percent left is
under `--min-weekly-pct`; the same flag and default as for Gemini, whose meter
is also read when agy runs any session of the job. Whose quota to spend, and
how fast, is the maintainer's policy, kept outside the repository in the
maintainer's local notes (`*.local.md`).

What may be delegated, who may delegate and why are in
[process](/docs/rules/process/delegate-down.md); routing is
[rule 9](/docs/rules/process/route-before-dispatch.md). The invocation
rules are [agy-invocation](/docs/rules/process/agy-invocation.md),
[dont-start-unfinishable](/docs/rules/process/dont-start-unfinishable.md)
and [agy-write-jobs](/docs/rules/process/agy-write-jobs.md). Flags and
output files are in the foreman section of
[tools/agents/README.md](/tools/agents/README.md). A subagent delegates
only into the delegation lane its brief names; with none named, do not
delegate and say so in your report.

To reach a foreman, run `python3 -I tools/agents/tell.py NAME MESSAGE`
([escalate to Main](/docs/rules/process/escalate-to-main.md) gives its exit
codes and what to do on exit 4).

1. **Quota first.** Read the meter of the picked entry's backend, where it
   has one: for agy, `agy -p '/usage'` in the background; for claude,
   `python3 -I tools/agents/claude_usage.py`, with `--cwd` a checkout claude
   trusts (an outer deadline includes lock queue time); the OpenCode Go and
   Codex meters are read by `pick` and foreman themselves; a local entry,
   or a free opencode or nvidia one, has no meter. Size the job to the pool
   left; with little left, choose a small job that is safe to abandon.
   Foreman repeats the check itself and refuses (exit 4, a deferred launch,
   or 2 with `--no-defer`; nothing started, no ledger row) when the model's
   metered weekly pool is under `--min-weekly-pct`, and refuses with exit 2
   when the meter is unreadable. The default is 1, so only an empty pool
   refuses (a 429 mid-run hangs foreman); pass a threshold sized to the
   job ("don't start work you can't finish"), for example
   `--min-weekly-pct 15` for a large survey. An exit 2 is final: report it
   and do the work yourself or leave it; never rerun in a loop. An exit 4
   is not a no: the pool is full and the launch waits, as an entry of
   admission's waiting set when admission refused it
   (`foreman: waiting as entry ID`; `admission.py waiting`, `cancel ID`)
   and as a deferred launch when one of foreman's own checks did
   (`deferred_launch.py list`, `cancel ID`; `tools/agents/README.md`,
   "deferred_launch.py"); do not rerun it, the sweep starts it and your
   launcher is woken when it ends.
   An exit 3 is no answer: its join of admission's waiting set gave
   none, and the job may still run; `admission.py waiting` lists it
   while it waits. Do not launch it again until you have looked.
2. **Lane and branch.** Use the lane your brief names and a new branch
   name, such as `delegate-STEP-WHAT`. A `--read-only` survey needs no
   branch and changes nothing in the lane.
3. **Prompt file.** Self-contained, per mode: see
   [prompts.md](prompts.md) for the checklist (orchestrator mode) and the
   template (single mode).
4. **Run it with the Bash tool in the background**
   (`run_in_background: true`), never in the foreground and never behind a
   polling loop; you are told when it exits:

   ```bash
   cd YOUR_LANE && python3 -I tools/agents/foreman.py \
       STEP LANE BRANCH PROMPT_FILE --single FLAGS \
       --parent PARENT_STEP --min-weekly-pct N --out OUT_DIR
   cd YOUR_LANE && python3 -I tools/agents/foreman.py \
       STEP WORKDIR PROMPT_FILE --single --read-only \
       FLAGS --parent PARENT_STEP --min-weekly-pct N --out OUT_DIR
   ```

   `FLAGS` are the model flags that
   `bazel run //tools/agents:model_chain -- foreman-args ENTRY --role ROLE`
   prints for the ENTRY on the first line of
   `bazel run //tools/agents:model_chain -- pick ROLE`, with ROLE `survey`,
   `clerk` or `dcfs-mechanical` as
   [delegate down](/docs/rules/process/delegate-down.md) says. When `pick`
   exits 3, or foreman refuses a role-only launch because the chain is
   exhausted, launch nothing: do the chunk yourself or leave it, and say
   which in your `Delegated:` line (step 9); a coordinator, a foreman
   session, stops and reports instead, as
   [delegate down](/docs/rules/process/delegate-down.md) says. The first is
   a write chunk; the second a survey (no branch; `WORKDIR` is only the
   working directory). `OUT_DIR` is where the results go: put it under your
   scratchpad. Omit `--single` for a whole step with review rounds
   (`--review-backend claude` for Claude reviews). A job whose model is
   Claude's says how it reaches it, as the paragraph below describes.
   A delegated chunk reaches it by `--role`, as
   [delegate down](/docs/rules/process/delegate-down.md) says.
   **A foreman session (a coordinator that dispatches runs) starts every run
   with `--detach`** and does not wait: `foreman.py ... --detach` puts the run
   in its own session and returns, so your turn ending, a crash or a login
   expiry cannot kill it. When it ends, a short notice resumes the session
   that launched it, not the main orchestrator; read `summary.md` under `--out`
   then. Without `--detach`, a foreman session's run is refused. Run a
   coordinator as a persistent session with `foreman_session.py` (README,
   "Foreman sessions"). A branch that holds commits main lacks is not reset:
   pass `--continue-branch` to carry on from it.

   **A job whose `--model` (or `--backend claude`) names a Claude model**
   (`haiku`, `sonnet`, `opus`, `claude-*`, `max/*`, `api/*`) **must also say
   `--role ROLE`**, the chain it belongs to (`dcfs-implementer`,
   `dcfs-mechanical`, `clerk`, ...; `tools/agents/model_chain.py` lists
   them). Foreman runs the model that chain picks now, free pools first,
   and logs `routed: PICK (role ROLE)`. The model the launch names must be
   that pick (the flags `foreman-args ENTRY --role ROLE` prints, from the
   same binary as `pick`); foreman refuses one that is not (exit 2, naming
   both), and one that says neither `--role` nor `--pin-model`, or both.
   A deferred launch re-runs the typed flags: a role-only launch re-picks;
   a typed `--model` that is no longer the pick is refused and the deferred
   record is dropped (`foreman.py:main`).
   `--model` may be left out under `--role`: the launch then asks the
   chain and runs the pick as it is. `--pin-model REASON` instead keeps
   the model you named and records why.
   A delegated chunk does not pin, because its role chain decides its model
   ([delegate down](/docs/rules/process/delegate-down.md)).
   A deciding review (`--deciding-review`) and a job whose model is not
   Claude's are not asked for either flag.
5. **Read the result.** Under `--out`: `worker.out` (the worker's text); in
   read-only mode also `report.md` (that text minus the `JOB-COMPLETE`
   line); `review*.out`, `summary.md` (with a token table), `tokens.json`
   (per-session token counts; for claude also cache creation, the model that
   answered, and the CLI's cost estimate; a count the CLI never reported is
   `null`, not 0), `usage.before` and `usage.after`. Foreman adds the run's
   dispatch-ledger row itself, in the dashboard directory. Verify its claims
   before you use them: grep or read what it cites.
6. **Check the lane** with `git status`: a non-JSON `AGY_ERROR` or 429
   makes foreman hang and can leave the lane mid-rebase (README, known
   issue); abort any rebase.
7. **Bounded chunks use `--single`**: no review round. A write chunk still
   gets a throwaway branch; ignore it.
8. **The ledger row is foreman's.** It adds one row for the run (step as you
   passed it, `agent=agy` (`claude-cli` for claude, `opencode` for
   opencode; `foreman.LEDGER_AGENTS`), tokens, per-session breakdown in
   `notes`). `STEP` is the plan step the chunk serves and names the output
   directory; `PARENT_STEP` is your own step, normally equal to `STEP` for
   a subagent delegating from its own step. Pass `--parent PARENT_STEP`
   (your own plan step) on every delegation: foreman writes it into
   `notes` as the token `parent=PARENT_STEP`, a stable contract that
   `dashboard_lanes.py ledger by-parent [STEP]` reads to total a step's
   own tokens against its delegated ones. Add a second row by hand only to
   record something foreman cannot know, such as the quota delta
   (`ledger add`, `notes=QUOTA_DELTA`).
9. **Report it.** Your step report gets a line
   `Delegated: WHAT, to MODEL, job output DIR, verified by HOW` (or
   `Delegated: none`; or, when `pick` exits 3,
   `Delegated: none, chain ROLE exhausted; WHAT done myself` (or
   `; WHAT left`)).
