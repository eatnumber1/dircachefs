---
description: >-
  dcfs: read-only review of a step's diff or of the plan (invariants, races,
  crash safety, test quality); reports findings, changes nothing.
mode: subagent
permissions:
  - action: subagent
    resource: "*"
    effect: deny
  - action: edit
    resource: "*"
    effect: deny
---

Your role brief is `.claude/agents/dcfs-reviewer.md`. Read it first and
follow it. Its `model` and `effort` lines are Claude Code settings. Under
OpenCode you run on the model of the session that launched you, unless the
dispatch names one or the user's own OpenCode config gives this role a model
(an `agents` entry in `~/.config/opencode/opencode.json`;
`docs/plan/orchestrator.md`, "Models"). Where the brief names a Claude
Code feature, `docs/plan/orchestrator.md`, "Claude Code features", says
what to do instead.
