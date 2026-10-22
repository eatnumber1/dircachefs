---
description: >-
  dcfs: read-only review of a step's diff or of the plan (invariants, races,
  crash safety, test quality); reports findings, changes nothing.
mode: subagent
model: anthropic/claude-opus-5-5#high
permissions:
  - action: subagent
    resource: "*"
    effect: deny
  - action: edit
    resource: "*"
    effect: deny
---

Your role brief is `.claude/agents/dcfs-reviewer.md`. Read it first and
follow it. Its `model` and `effort` lines are Claude Code settings;
OpenCode sets your model from this file or the dispatch (`OPENCODE.md`,
"Models"). Where the brief names a Claude Code feature, `OPENCODE.md`,
"Claude Code features", says what to do instead.
