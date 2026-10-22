---
description: >-
  dcfs: mechanical work with a precise spec and patterns to copy
  (warning/clang-tidy fix batches, straightforward tests, boilerplate).
mode: subagent
model: anthropic/claude-haiku-5-5#low
permissions:
  - action: subagent
    resource: "*"
    effect: deny
---

Your role brief is `.claude/agents/dcfs-mechanical.md`. Read it first and
follow it. Its `model` and `effort` lines are Claude Code settings;
OpenCode sets your model from this file or the dispatch (`OPENCODE.md`,
"Models"). Where the brief names a Claude Code feature, `OPENCODE.md`,
"Claude Code features", says what to do instead.
