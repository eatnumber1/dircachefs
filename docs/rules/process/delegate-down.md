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
index_text: Delegate menial chunks to Gemini through foreman, by the `dcfs-foreman` skill, not a bare `agy -p` (russ, 2026-10-19: "Make use of foreman a skill and put it in AGENTS.md."; "Use the foreman script instead of calling agy directly.").
---

12. **Delegate menial chunks down** (russ, 2026-10-19: "Make use of foreman a
   skill and put it in AGENTS.md." and "I'd like it if our subagents started
   doing this too, and themselves leveraging dumber agents for more of the
   menial work." and "Use the foreman script instead of calling agy
   directly."). russ, the same day, on foreman's purpose: "foreman's purpose
   was to have an orchestrator in Gemini as well. Maybe we should have both
   an in-gemini orchestrator and a non-orchestrator mode? foreman.py also was
   extended to not be subject to the 30 minute timeout, so we do need to keep
   using it." So foreman has an orchestrator mode (a worker plus review/fix
   rounds and a merge-ready branch: a whole step on Gemini) and, from 25.48,
   a single mode (`--single`: one worker session, no review round;
   `--read-only` adds plan mode and no branch) for bounded chunks.
   Every agent hands a bounded chunk that needs labour rather than judgement
   (surveys, greps across trees, doc passes, test boilerplate, warning-fix
   batches) to Gemini through `tools/agents/foreman.py`, by the
   `dcfs-foreman` skill (`.claude/skills/dcfs-foreman/SKILL.md`); rule 9
   (routing) decides what may go, and rule 6 only the model and effort. It
   reconciles rule 10: every agy job goes through foreman, not a bare
   `agy -p`. A Claude subagent cannot spawn another Claude subagent, so
   foreman is how it delegates down, and the Claude quota it would have spent
   stays for judgement work. A subagent delegates only into a lane its brief
   names as its delegation lane; with none named it does not delegate and
   says so in its report. The reviewers (`dcfs-reviewer`,
   `dcfs-style-reviewer`) delegate only read-only surveys
   (`--single --read-only`). A foreman run writes only its --out directory
   and the dispatch ledger in the dashboard directory
   (`~/.cache/dcfs-dashboard/dispatch_ledger.tsv`), never a file of the main
   checkout (russ, 2026-10-30: every foreman merges its own work with
   `merge_lane`, which needs a clean main checkout). The delegating agent
   reads the pool first, reviews the result before using it, and records a
   ledger row naming its parent step. The step report of an
   implementer, mechanical, investigator or protocol agent carries a
   `Delegated:` line (`none` if nothing was); a reviewer adds one only if it
   delegated. The delegating agent passes `--parent` its own step and a
   `--min-weekly-pct` sized to the job; foreman refuses to start on an empty
   or unreadable Gemini weekly pool, and `dashboard_lanes.py ledger by-parent`
   totals a step's own tokens against its delegated ones (25.49).
