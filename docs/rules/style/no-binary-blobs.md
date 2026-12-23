---
id: rule-no-binary-blobs
kind: local
mechanized: repo_shape:approved_binaries
audience: [author, style-review]
strength: rule
section: 3
order: 70
layout: bullet
title: No binary blobs
index: style
index_order: 570
index_text: No binary blobs in the repository without russ's permission (russ, 2026-10-21: "no binary blobs in the repository without my permission"); each is listed in `tools/approved_binaries.txt`.
---

No binary file in the repository without russ's permission: bring an external
artifact in as a pinned Bazel external, and list an approved binary in
`tools/approved_binaries.txt`.

<!-- background -->

**No binary blobs in the repository without russ's permission** (russ,
2026-10-21: "no binary blobs in the repository without my permission").
A binary cannot be reviewed as a diff, carries content and a licence
nobody has read, and stays in history forever. An external artifact comes
in as a pinned Bazel external (sha256-checked, as
`rule-third-party-by-bazel` says), not as a file.
"Binary" is git's own classification: `git ls-files --eol` shows
`i/-text` for the index side. Every such tracked file is listed in
`tools/approved_binaries.txt` (path, approver and date, reason), and
`tools/repo_shape.py` fails on a binary that is not listed and on a row
whose file is gone or no longer binary (step 25.86).
