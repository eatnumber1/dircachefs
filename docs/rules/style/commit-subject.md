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
index_text: Commit subjects start with the plan step; the body says why and ends with the Co-Authored-By trailer of the model that wrote the commit (russ, 2026-10-18).
---

**Commit subject**: `N.M: area: what changed` for a plan step (`23.4:
copy_file_range, the ioctl allowlist and O_TMPFILE`); `plan:`, `notes:`
and `agents:` for orchestrator edits, notes and agent instructions, and
`style:` for a mechanical reformat (1.1). No trailing period; about
72 columns (62 of 323 are longer). The `Reviewed-By:` trailers of a step's
tip are land's, built from the recorded review verdicts, never typed
(`tools/agents/README.md`, "review_verdict").
