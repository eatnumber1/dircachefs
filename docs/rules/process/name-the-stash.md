---
id: rule-name-the-stash
kind: local
mechanized: //tools/agents:bash_guard_test
audience: [author, orchestrator]
strength: rule
purpose: The newest stash entry may be another one than you think, and dropping it loses work.
who: [everyone]
applies_when: You run `git stash drop` or `git stash pop`.
section: name-the-stash
order: 10
layout: bullet
title: Name the stash you drop
index: process
index_order: 237
index_text: Never `git stash drop` or `git stash pop` without `stash@{N}`, or in one command with the stash before it; bash_guard refuses it.
---

An agent must not run `git stash drop` or `git stash pop` without the name of
a `git stash` entry. An agent must not run `git stash drop` or
`git stash pop` in a command with `git stash push`.

<!-- background -->

On 2026-10-25 a `git stash push` failed and the `git stash drop` after the `;`
took an older entry, which was found again among the unreachable commits
(F165). `&&` does not help: `git stash push` with nothing to save exits 0. So
the entry (`stash@{N}`) is read from a `git stash list` of its own.
`tools/agents/bash_guard.cc` refuses both.
