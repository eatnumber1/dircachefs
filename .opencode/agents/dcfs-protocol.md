---
description: >-
  dcfs: steps touching subtle invariants (the write-through protocol, the
  dirty set and recovery, identity, crash and failure handling, mount
  namespaces, the TLA+ model).
mode: subagent
model: anthropic/claude-opus-5-5#high
permissions:
  - action: subagent
    resource: "*"
    effect: deny
---

Your role brief is `.claude/agents/dcfs-protocol.md`. Read it first and
follow it. Its `model` and `effort` lines are Claude Code settings;
OpenCode sets your model from this file or the dispatch (`OPENCODE.md`,
"Models"). Where the brief names a Claude Code feature, `OPENCODE.md`,
"Claude Code features", says what to do instead.
