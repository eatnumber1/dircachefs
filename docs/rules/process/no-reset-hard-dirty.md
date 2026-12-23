---
id: rule-no-reset-hard-dirty
kind: local
mechanized: //tools/agents:bash_guard_test
audience: [author, orchestrator]
strength: rule
section: no-reset-hard-dirty
order: 10
layout: bullet
title: No reset hard dirty
index: process
index_order: 230
index_with: no-bazel-run-fast
---

Never `git reset --hard` on a tree with uncommitted changes to tracked files:
commit or `git stash` first; bash_guard refuses it.

<!-- background -->

Never run `git reset --hard` on a tree with uncommitted changes to tracked
files: it discards them with no way back. Commit or `git stash` first (a
clean tree is fine). Source: plan step 25.67 (russ approved 2026-10-20);
`tools/agents/bash_guard.py` refuses it when `git status` shows changes.
