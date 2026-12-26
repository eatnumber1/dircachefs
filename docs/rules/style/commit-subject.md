---
id: rule-commit-subject
kind: local
mechanized: none
audience: [author, style-review, fact-check]
strength: rule
section: 7
order: 50
layout: bullet
title: Commit subject
index: style
index_order: 680
index_text: Commit subjects start with the plan step, or the followups row that owns a change outside a step (Church's reading, 2026-11-07); the body says why and its final trailer block includes the Co-Authored-By trailer of the model that wrote the commit (russ, 2026-10-18; the block it stands in is Main's ruling, 2026-12-04, not russ's words, row F1364).
---

A commit subject must start with a prefix that names the step, the follow-up
row or the kind of the work. A commit subject must fit 72 columns. A commit
subject must not end with a period.

<!-- background -->

**Commit subject**: `N.M: area: what changed` for a plan step (`23.4:
copy_file_range, the ioctl allowlist and O_TMPFILE`), and
`FNNN: area: what changed` for a change that a row of
`docs/plan/followups/` owns outside a plan step
(`F605: dcfs/fuse: ...`); an edit that `plan:`, `process:`, `notes:` or
`agents:` covers keeps that prefix and names its row next
(`process: F746: ...`). `plan:`, `process:`, `notes:` and `agents:` are
for orchestrator edits, process and rule text, notes and agent
instructions; `style:` and `warnings:` for a mechanical reformat or a
warning batch (1.1); `audits:` for an audit; `R<n>:` or `R<n>.<m>:` for a
fix step of `docs/plan/review-fixes.md` (never a finding label such as
`N4:`). No trailing period; at most 72 columns.
The format is the agents' own (russ, 2026-12-22: "that's entirely your
construction, but having some structure is fine with me so I didn't change
it"); the row form is Church's, 2026-11-07.

`//tools:commit_subjects_test` (`//tools:commit_subjects`) checks
that the subject starts with a listed step or row prefix (and not a
finding label such as `N4:`), is at most 72 columns and, in a row `F<n>:`
subject, does not name `plan:`, `process:`, `notes:` or `agents:` after
the label. The rule's order applies to a row subject only; a
step-labelled subject with a reserved word after the label is not
checked. It does not check that there is no trailing period, that an
area is present, the right word for the kind of edit, or which unit owns
the change. The script's body checks are
[the commit body's](/docs/rules/style/commit-body.md) clauses, not this
rule's.
