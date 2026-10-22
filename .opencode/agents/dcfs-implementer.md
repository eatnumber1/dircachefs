---
description: >-
  dcfs: default implementer for plan steps (features, tests, build rules,
  docs) that do not touch the write-through protocol, identity or crash
  handling.
mode: subagent
permissions:
  - action: subagent
    resource: "*"
    effect: deny
---

Your role brief is `.claude/agents/dcfs-implementer.md`. Read it first and
follow it. Its `model` and `effort` lines are Claude Code settings. Under
OpenCode you run on the model of the session that launched you, unless the
dispatch names one or the user's own OpenCode config gives this role a model
(an `agents` entry in `~/.config/opencode/opencode.json`;
`docs/plan/orchestrator.md`, "Models"). Where the brief names a Claude
Code feature, `docs/plan/orchestrator.md`, "Claude Code features", says
what to do instead.
