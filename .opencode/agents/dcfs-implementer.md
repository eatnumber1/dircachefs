---
description: >-
  dcfs: default implementer for plan steps (features, tests, build rules,
  docs) that do not touch the write-through protocol, identity or crash
  handling.
mode: subagent
model: anthropic/claude-sonnet-5-5#medium
permissions:
  - action: subagent
    resource: "*"
    effect: deny
---

Your role brief is `.claude/agents/dcfs-implementer.md`. Read it first and
follow it. Its `model` and `effort` lines are Claude Code settings;
OpenCode sets your model from this file or the dispatch (`OPENCODE.md`,
"Models"). Where the brief names a Claude Code feature, `OPENCODE.md`,
"Claude Code features", says what to do instead.
