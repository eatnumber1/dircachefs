---
id: rule-main-checkout-never-dirty
kind: local
mechanized: //tools:githooks_test
audience: [orchestrator]
strength: rule
purpose: Twice in one night an agent left uncommitted edits in the main checkout (Main, 2026-11-18).
who: [everyone]
applies_when: You bring the main checkout up to date or work near it.
section: merge-through-merge-lane
order: 30
layout: block
title: The main checkout
index: process
index_order: 94
index_text: The main checkout is never left dirty and nobody works in it (Main, message 704); Integration alone moves it, by a fast-forward to what the merge queue submitted, git merge --ff-only (row F1117).
---

An agent must not edit a file in the main checkout. Only Integration may move
the main checkout. Integration must move the main checkout by fast-forward.

<!-- background -->

The merge queue moves main on GitHub ([how a range
is submitted](/docs/rules/process/submitting.md)). Integration brings the main
checkout after it, and writes nothing else there:

```bash
git fetch origin && git merge --ff-only origin/main
```

A change is edited, tested and committed in a lane, on a branch, and reaches
the main checkout only this way ([lane
clones](/docs/rules/process/lane-clones.md)). Before the queue one merge of the
lane's branch in the main checkout did that (Main, message 704; `--ff-only`
since row F1117: a conflicted merge leaves `MERGE_HEAD` and unmerged paths
there, the dirt this rule forbids).

Why: twice on the night of 2026-11-18 an agent edited files in the main checkout
and left them uncommitted (Main, message 704). It worked under russ's
permission of that day, "they have my permission to skip all our normal tooling
and commit directly to main", which never made the main checkout a place to
edit files.

Mechanized: the guard on main (`tools/githooks/reference-transaction`)
refuses to move main unless the work tree and index equal the new tip
exactly, with no untracked file (`git merge --ff-only` has written the
tip's files by then); `//tools:githooks_test` shows a dirty checkout
refused and a clean one allowed.
