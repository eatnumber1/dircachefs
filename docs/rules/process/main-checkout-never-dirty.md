---
id: rule-main-checkout-never-dirty
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: merge-through-merge-lane
order: 30
layout: block
title: The main checkout is never dirty
index: process
index_order: 94
index_text: A direct commit to main is still made on a branch in the lane of the agent doing the work, and only its merge reaches the main checkout, which is never left dirty (Main, message 704, under lane clones; russ's permission, 2026-11-18: "they have my permission to skip all our normal tooling and commit directly to main"); that merge is a fast-forward, git merge --ff-only (row F1117).
---

**russ's permission to commit directly to main does not lift
[lane clones](/docs/rules/process/lane-clones.md): the work is still done on
a branch in the lane of the agent doing the work (a foreman's own lane, or a
worker's), and only its merge reaches the main checkout, so the main checkout
is never left dirty** (Main, message 704, row F1117, a ruling under
lane clones, whose steps run in lanes and never in the main checkout). russ's
words (2026-11-18): "they have my permission to skip all our normal tooling and
commit directly to main"; and again, for the release-delay fix (2026-11-18, as
Main's message 704 gives it): "Direct to main now". In Main's reading, the
permission skips `tools/agents:land` and its reviews; it does not make the main
checkout a place to edit files.

The form is Main's (message 704): edit, test and commit in the lane; then one
merge of that branch in the main checkout, with nothing else written there.
That merge is `git merge --ff-only` (an addition to message 704, which asks
only for one merge; row F1117): a branch that does not fast-forward is rebased
in its lane, never merged with a merge commit in the main checkout, since a
conflicted merge leaves `MERGE_HEAD` and unmerged paths there, the dirt this
rule forbids. It is the same fast-forward that
[merge through merge_lane](/docs/rules/process/merge-through-merge-lane.md)
makes.

Why: twice on the night of 2026-11-18 (Erlang about 23:10 PST, Dijkstra
about 01:40 PST), a foreman working under that permission edited files in
the main checkout and left them uncommitted. `tools/agents/foreman.py`
refuses every launch while the main checkout is not clean
(`main_checkout_dirt`), so every foreman's launches failed until the
checkout was cleaned (Main, message 704).

Mechanized: none yet. Row F1139 is to prevent the edit: a PreToolUse hook
on Edit, Write, MultiEdit and NotebookEdit that refuses a path under the main
checkout outside `lanes/`, reusing `bash_guard.py`'s main-checkout lookup
(`.claude/settings.json` hooks only `Bash|Monitor` and `Agent` today).
`main_checkout_dirt` stays the backstop: it lists the paths that
`git status --porcelain` reports, but cannot name whose edits they are,
since an uncommitted edit has no author in git.
