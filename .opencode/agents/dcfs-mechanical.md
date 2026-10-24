---
description: >-
  dcfs: mechanical work with a precise spec and patterns to copy
  (warning/clang-tidy fix batches, straightforward tests, boilerplate).
mode: subagent
permissions:
  - action: subagent
    resource: "*"
    effect: deny
---

Your role brief is `.claude/agents/dcfs-mechanical.md`. Read it first and
follow it. Its `model` and `effort` lines are Claude Code settings. Your
model and effort come from the dispatch. If the brief names a Claude Code
feature, use the nearest equivalent and say so in your report.

Before you report, run `docs/rules/checklist-coder.md` on your diff and
commits (`docs/rules/agents/end-of-work-checklists.md`).
