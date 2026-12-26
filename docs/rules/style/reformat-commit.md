---
id: rule-reformat-commit
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.1
order: 20
layout: bullet
title: A mechanical reformat commit
index: style
index_order: 60
index_text: A mechanical reformat commit uses the `style:` prefix (orchestrator ruling, 2026-10-18).
---

A reformat commit may use the `style:` prefix. `.git-blame-ignore-revs` must
list each reformat commit.

<!-- background -->

**A mechanical reformat commit** (clang-format, shfmt) may use the `style:`
commit prefix (section 7) and is listed in `.git-blame-ignore-revs`
(orchestrator ruling, 2026-10-18).
