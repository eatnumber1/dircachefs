---
description: >-
  dcfs: steps touching subtle invariants (the write-through protocol, the
  dirty set and recovery, identity, crash and failure handling, mount
  namespaces, the TLA+ model).
mode: subagent
permissions:
  - action: subagent
    resource: "*"
    effect: deny
---

Your role brief is `.claude/agents/dcfs-protocol.md`. Read it first and
follow it. Its `model` and `effort` lines are Claude Code settings. Your
model and effort come from the dispatch. If the brief names a Claude Code
feature, use the nearest equivalent and say so in your report.

Before you report, run `docs/rules/checklist-coder.md` on your diff and
commits (`docs/rules/agents/end-of-work-checklists.md`).
