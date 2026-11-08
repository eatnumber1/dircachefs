---
id: rule-commit-to-main
kind: local
mechanized: none
audience: [author]
strength: rule
section: commit-to-main
order: 10
layout: bullet
title: Commit to main
index: process
index_order: 360
index_with: repo-is-the-notebook
---

Commit at sensible points without asking (russ, 2026-10-05), and land every
change, docs and plan bookkeeping included, through `tools/agents:land`;
nothing is committed directly on `main` (russ, 2026-11-01:
[docs are code](/docs/rules/process/docs-are-code.md),
`docs/plan/followups.tsv` row F338). Subagents commit on their step branches.
Never push.
