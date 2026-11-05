# Effort: observability (foreman: Lamport, was foreman-11)

An index of links, not copies: each rule is homed in its rule file.

## Scope (russ, 2026-11-01)

- Owns model selection and chain construction: the chains, the pools, the
  evidence (trials, escape rates, provenance), and keeping free and
  perishable capacity used. russ: "I think I want a permanent foreman who
  owns this category of work."
- Widened: knowing how the project is doing (liveness, pacing, scheduled
  checks, Mission Control). russ: "I really just want to know two things: how
  are we doing now ... and what work remains."

## Rules that bear on it

- Messages to Main and to other foremen: `docs/rules/index-foreman.md`
  (escalate only; the inbox between foremen).
- [Route, do not report](/docs/rules/process/routing-duty.md) (russ,
  2026-11-05: "Isn't Lamport supposed to be doing that?"); the mechanical
  liveness flag it will read is row F515
- [Spend perishable quota](/docs/rules/process/spend-perishable-quota.md)
- [Pace Claude quota](/docs/rules/process/pace-claude-quota.md)
- [Live quota readings](/docs/rules/process/live-quota-readings.md)
- [Delegate down](/docs/rules/process/delegate-down.md)
- [Merge through merge_lane](/docs/rules/process/merge-through-merge-lane.md)
- [Warm lanes only](/docs/rules/process/warm-lanes-only.md)

Liveness (Main, 2026-11-01): "moving" means a live run or a change since the
last check, not a recent turn; a foreman idle for over an hour with work
queued gets one inbox message, and that includes Lamport. The rule is in
[spend perishable quota](/docs/rules/process/spend-perishable-quota.md).

CI health is part of knowing how the project is doing (russ, 2026-11-01).
Each scheduled check reads the latest GitHub Actions runs of every workflow,
scheduled ones included (mutation testing, sweeps), with `gh run list` from
the main checkout. A red job goes to its owning foreman (tests and mutation:
Hoare; tooling: Hopper; and so on) with a followups row; Main hears only of a
failure with no owner or one that blocks merges.

Paused until the repo is public (russ, 2026-11-01): GitHub CI is unavailable
(its minutes are spent, row F392), so the checks do not read CI runs and the
lane presubmit alone gates merges. Resume the CI duty above when the repo goes
public.

Never end a turn idle with work queued (Main, 2026-11-01). Before a turn
ends, one holds: (a) a run is in flight and its completion notice will wake
you; (b) one line says what blocks you (a review, a quota, russ, another
foreman); (c) the queue is empty. The dashboard flag and the nudge are only
a backstop.

Rulings: free first (free > Yubaba > agy > Max); the DeepSeek credit pool is
last in every chain; no `anthropic/*` through OpenCode; Max is for foreman
sessions, Main, then deciding reviews on protocol work.

## Design notes

- [Model selection](/docs/plan/notes/model-selection-2026-11-01.md)
- [agy quota](/docs/plan/notes/agy-quota-2026-11-01.md)
- [Mission Control: two views](/docs/plan/notes/dashboard-two-views-2026-11-01.md)

## Open rows (docs/plan/followups.tsv)

F351, F352, F355, F371, F376, F383-F387, F344, F346.

## Branches and keep-refs

Branch `liveness` (F386). Keep-refs for freed lanes are named
`keep-wip-*` and `keep/lane-N/*` in the main repository.

## Waiting on

The F386 liveness panel; the Claude Max reset (2026-11-06) for the dated
duties of F376. Free capacity returns in this order: NVIDIA glm (the 429
windows move; the foreman records them), opencode free (capped to 11-05),
Gemini week (11-07), agy Claude and GPT (11-07), Argon (11-08), Go month
(11-24). Yubaba is a separate host, one job at a time: probe it with
`/v1/models` and the key, not by ping.

Landing: through `tools/agents:land` (`docs/rules/agents/commit-to-main.md`).
