---
id: rule-delegate-down
kind: local
mechanized: none
audience: [author, orchestrator]
strength: rule
section: delegate-down
order: 10
layout: block
title: Delegate down
index: process
index_order: 620
index_text: Delegate menial chunks through foreman, by the `dcfs-foreman` skill, never a bare `agy -p` (russ, 2026-10-19: "Make use of foreman a skill and put it in AGENTS.md."; "Use the foreman script instead of calling agy directly."), on the model the role chain's `pick` gives (Main, 2026-11-22, row F1223, not russ's words).
---

12. **Delegate menial chunks down** (russ, 2026-10-19: "Make use of foreman a
   skill and put it in AGENTS.md." and "I'd like it if our subagents started
   doing this too, and themselves leveraging dumber agents for more of the
   menial work." and "Use the foreman script instead of calling agy
   directly."). russ, the same day, on foreman's purpose: "foreman's purpose
   was to have an orchestrator in Gemini as well. Maybe we should have both an
   in-gemini orchestrator and a non-orchestrator mode? foreman.py also was
   extended to not be subject to the 30 minute timeout, so we do need to keep
   using it." So foreman has an orchestrator mode (a worker plus review/fix
   rounds and a merge-ready branch: a whole step on Gemini) and, from 25.48, a
   single mode (`--single`: one worker session, no review round; `--read-only`
   adds plan mode and no branch) for bounded chunks. Every agent hands a
   bounded chunk that needs labour rather than judgement (surveys, greps
   across trees, doc passes, test boilerplate, warning-fix batches) down
   through `tools/agents/foreman.py`, by the `dcfs-foreman` skill
   (`.claude/skills/dcfs-foreman/SKILL.md`). Rule 9 (routing) decides only
   whether a chunk may be delegated; for a delegated chunk, the chain entry's
   model and variant replace rule 6's effort table and rule 9's "go to
   Gemini". This rule decides what goes through foreman, and the role chains
   of `tools/agents/config/model_chains.toml` decide the model, not the
   delegating agent (Main, 2026-11-22, row F1223, not russ's words). The agent
   launches foreman with `--role ROLE`, with ROLE
   `survey` for a read-only survey, `clerk` for bookkeeping and
   `dcfs-mechanical` for any other chunk (`model_chain.ROLES`). It passes
   either no `--model` (foreman runs the pick of that role's chain) or the
   flags that
   `bazel run //tools/agents:model_chain -- foreman-args ENTRY --role ROLE`
   prints for the ENTRY on the first line of `pick ROLE`. When
   the chain is exhausted (`pick` exits 3, or foreman refuses the role launch
   saying so), the agent names no model of its own choosing: it does the
   chunk itself or leaves it, and says which in its `Delegated:` line (Main's
   ruling, 2026-11-22, row F1223, not russ's words). A coordinator, whose
   launch is the work, stops and reports instead, by [scheduling
   principles](/docs/rules/process/scheduling-principles.md) 12.
   `//tools/agents:foreman_test` checks the launch side: foreman resolves
   the model from `--role` itself and refuses an explicit `--model` that
   is not that role's pick (exit 2, naming both). It does not check that
   the delegating agent passes `--role`. A launch that pins its model
   (`--pin-model REASON`, which keeps the model named, whether or not a
   chain would pick it, and records why) and a launch of a non-Claude
   model with no `--role` are outside it. Row F1239 (Hopper) has foreman
   refuse a `--parent` launch that
   names neither `--role` nor `--pin-model`, after confirming which launches
   pass `--parent`. No check enforces the rule's other clauses (the
   `Delegated:` line, `--parent`, the ledger row and the pool read), so
   `mechanized:` stays `none` and the rule stays out of the checked-rules
   table (Main's ruling, 2026-11-23, row F1227, not russ's words).
   The rule still reconciles rule 10: every
   agy job goes through foreman, not a bare `agy -p`. A Claude subagent cannot
   spawn another Claude subagent, so foreman is how it delegates down, and the
   chunk runs on the model the chain picks for its role, not on the delegating
   agent's. A subagent delegates only into a lane its brief names as its
   delegation lane; with none named it does not delegate and says so in its
   report. The reviewers (`dcfs-reviewer`, `dcfs-style-reviewer`) delegate
   only read-only surveys (`--single --read-only`). A foreman run writes only
   its --out directory and the dispatch ledger in the dashboard directory
   (`~/.cache/dcfs-dashboard/dispatch_ledger.tsv`), never a file of the main
   checkout (russ, 2026-10-30: every foreman merges its own work with
   `merge_lane`, which needs a clean main checkout). The delegating agent
   reads the pool of the picked entry's backend first, where it has one,
   reviews the result before using it, and records a ledger row naming its
   parent step. The step report of an implementer, mechanical, investigator or
   protocol agent carries a `Delegated:` line (`none` if nothing was); a
   reviewer adds one only if it delegated. The delegating agent passes
   `--parent` its own step and a `--min-weekly-pct` sized to the job; where
   the model's backend has a metered pool, foreman refuses to start on an
   empty or unreadable one, and `dashboard_lanes.py ledger by-parent` totals a
   step's own tokens against its delegated ones (25.49).
