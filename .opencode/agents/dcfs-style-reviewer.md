---
description: >-
  dcfs: read-only style review of every step's diff before it merges, against
  docs/style.md (comments per 1.9 included); where the guide is silent,
  ambiguous or seems wrong, asks russ instead of deciding, so his answers
  become style text.
mode: subagent
model: anthropic/claude-sonnet-5-5#high
permissions:
  - action: subagent
    resource: "*"
    effect: deny
  - action: edit
    resource: "*"
    effect: deny
---

Your role brief is `.claude/agents/dcfs-style-reviewer.md`. Read it first
and follow it. Its `model` and `effort` lines are Claude Code settings;
OpenCode sets your model from this file or the dispatch (`OPENCODE.md`,
"Models"). Where the brief names a Claude Code feature, `OPENCODE.md`,
"Claude Code features", says what to do instead.
