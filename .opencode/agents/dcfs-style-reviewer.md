---
description: >-
  dcfs: read-only style review of every step's diff before it merges, against
  docs/style.md (comments per 1.9 included); where the guide is silent,
  ambiguous or seems wrong, asks russ instead of deciding, so his answers
  become style text.
mode: subagent
permissions:
  - action: subagent
    resource: "*"
    effect: deny
  - action: edit
    resource: "*"
    effect: deny
---

Your role brief is `.claude/agents/dcfs-style-reviewer.md`. Read it first and
follow it. Its `model` and `effort` lines are Claude Code settings. Under
OpenCode you run on the model of the session that launched you, unless the
dispatch names one or the user's own OpenCode config gives this role a model
(an `agents` entry in `~/.config/opencode/opencode.json`;
`docs/plan/orchestrator.md`, "Models"). Where the brief names a Claude
Code feature, `docs/plan/orchestrator.md`, "Claude Code features", says
what to do instead.
