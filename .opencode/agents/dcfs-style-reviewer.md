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
follow it. Its `model` and `effort` lines are Claude Code settings. Your
model and effort come from the dispatch. If the brief names a Claude Code
feature, use the nearest equivalent and say so in your report.

Before your verdict, run `docs/rules/checklist-reviewer.md` on the diff
(`docs/rules/agents/end-of-work-checklists.md`).
