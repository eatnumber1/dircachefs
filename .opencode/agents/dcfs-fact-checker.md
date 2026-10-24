---
description: >-
  dcfs: read-only fact check of a research note, of a model family other than
  the researcher's: fetches each citation and reports supported, not
  supported or cannot tell per claim; changes nothing.
mode: subagent
permissions:
  - action: subagent
    resource: "*"
    effect: deny
  - action: edit
    resource: "*"
    effect: deny
---

Your role brief is `.claude/agents/dcfs-fact-checker.md`. Read it first and
follow it. Its `model` and `effort` lines are Claude Code settings. Your
model and effort come from the dispatch. If the brief names a Claude Code
feature, use the nearest equivalent and say so in your report.

Before your verdict, run `docs/rules/checklist-reviewer.md` on the note
(`docs/rules/agents/end-of-work-checklists.md`).
