---
id: rule-end-of-work-checklists
kind: local
mechanized: none
audience: [author]
strength: rule
section: end-of-work-checklists
order: 10
layout: bullet
title: End-of-work checklists
index: process
index_order: 750
index_text: Run your role's end-of-work checklist before you report, give a verdict or dispatch or merge (russ, 2026-10-23, "I like the idea of checklists that are done at the end of work").
---

Run your role's end-of-work checklist before you report, give a verdict or
dispatch or merge (russ, 2026-10-23: "I like the idea of checklists that are
done at the end of work"; style.md "is a massive document, so if we don't do
anything like that I'd be worried about limited attention"). One file per role
under `docs/rules/`: [coder](/docs/rules/checklist-coder.md),
[reviewer](/docs/rules/checklist-reviewer.md) and
[orchestrator](/docs/rules/checklist-orchestrator.md). Each question links the
rule file it checks and restates none. `tools/repo_shape.py` checks the
questions and their links; foreman puts the reviewer checklist in every review
prompt and tells a worker to run the coder checklist before its report.
