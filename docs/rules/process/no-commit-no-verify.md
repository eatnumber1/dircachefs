---
id: rule-no-commit-no-verify
kind: local
mechanized: //tools/agents:bash_guard_test
audience: [author, orchestrator]
strength: rule
purpose: The presubmit runs the hook's check again, so a skipped hook only moves the refusal to after the tests.
who: [everyone]
applies_when: The commit-msg hook refuses your commit.
section: no-commit-no-verify
order: 10
layout: bullet
title: No commit without its hook
index: process
index_order: 235
index_text: Never `git commit --no-verify` or `-n`: change the message to what the hook asks for; bash_guard refuses it.
---

An agent must not run `git commit` or `git merge` with `--no-verify`.

<!-- background -->

The hook runs `//tools:commit_subjects` on the message, and the presubmit
runs it again on the range. `tools/agents/bash_guard.py` refuses the
option (Mechanization, 2026-12-26).
