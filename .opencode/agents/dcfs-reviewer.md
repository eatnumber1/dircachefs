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
follow it. Its `model` and `effort` lines are Claude Code settings. Your
model and effort come from the dispatch. If the brief names a Claude Code
feature, use the nearest equivalent and say so in your report.

Before your verdict, run `docs/rules/checklist-reviewer.md` on the diff
(`docs/rules/agents/end-of-work-checklists.md`).
