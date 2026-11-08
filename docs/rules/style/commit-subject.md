---
id: rule-commit-subject
kind: local
mechanized: //tools:commit_subjects_test
audience: [author, style-review, fact-check]
strength: rule
section: 7
order: 50
layout: bullet
title: Commit subject
index: style
index_order: 680
index_text: Commit subjects start with the plan step, or the followups row that owns a change outside a step (Church's decision, 2026-11-07); the body says why and ends with the Co-Authored-By trailer of the model that wrote the commit (russ, 2026-10-18).
---

**Commit subject**: `N.M: area: what changed` for a plan step (`23.4:
copy_file_range, the ioctl allowlist and O_TMPFILE`), and
`FNNN: area: what changed` for a change that a row of
`docs/plan/followups.tsv` owns outside a plan step
(`F605: dcfs/fuse: ...`); `plan:`, `process:`, `notes:` and `agents:` for
orchestrator edits, process and rule text, notes and agent instructions;
`style:` and `warnings:` for a mechanical reformat or a warning batch
(1.1); `audits:` for an audit; `R<n>:` or `R<n>.<m>:` for review
findings. No trailing period; about 72 columns (62 of 323 are
longer). (Church's decision, 2026-11-07, on Brooks's report that
row-owned changes to `dcfs/` had no form and borrowed `plan:`: the row
stands where the step stands.)
