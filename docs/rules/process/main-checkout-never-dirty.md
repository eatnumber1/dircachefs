---
id: rule-main-checkout-never-dirty
kind: local
mechanized: //tools:githooks_test
audience: [orchestrator]
strength: rule
purpose: Twice in one night an agent left uncommitted edits in the main checkout (Main, 2026-11-18).
who: [everyone]
applies_when: You commit to main or work near the main checkout.
section: merge-through-merge-lane
order: 30
layout: block
title: The main checkout is never dirty
index: process
index_order: 94
index_text: A direct commit to main is still made on a branch in the lane of the agent doing the work, and only its merge reaches the main checkout, which is never left dirty (Main, message 704, under lane clones; russ's permission, 2026-11-18: "they have my permission to skip all our normal tooling and commit directly to main"); that merge is a fast-forward, git merge --ff-only (row F1117).
---

Never edit files in the main checkout: work on a branch in your lane and land it
there only by `git merge --ff-only`; the guard on main refuses to move main
unless the checkout equals the new tip.

<!-- background -->

**russ's permission to commit directly to main does not lift
[lane clones](/docs/rules/process/lane-clones.md): the work is still done on
a branch in the lane of the agent doing the work (a session's own lane, or a
worker's), and only its merge reaches the main checkout, so the main checkout
is never left dirty** (Main, message 704, row F1117, a ruling under
lane clones, whose steps run in lanes and never in the main checkout). russ's
words (2026-11-18): "they have my permission to skip all our normal tooling and
commit directly to main"; and again, for the release-delay fix (2026-11-18, as
Main's message 704 gives it): "Direct to main now". In Main's reading, the
permission skips the usual tooling and its reviews; it does not make the main
checkout a place to edit files.

The form is Main's (message 704): edit, test and commit in the lane; then one
merge of that branch in the main checkout, with nothing else written there.
That merge is `git merge --ff-only` (an addition to message 704, which asks
only for one merge; row F1117): a branch that does not fast-forward is rebased
in its lane, never merged with a merge commit in the main checkout, since a
conflicted merge leaves `MERGE_HEAD` and unmerged paths there, the dirt this
rule forbids. It is the same fast-forward that
the landing in AGENTS.md makes.

Why: twice on the night of 2026-11-18, an agent working under that
permission edited files in the main checkout and left them uncommitted
(Main, message 704).

Mechanized: the guard on main (`tools/githooks/reference-transaction`)
refuses to move main unless the work tree and index equal the new tip
exactly, with no untracked file (`git merge --ff-only` has written the
tip's files by then); `//tools:githooks_test` shows a dirty checkout
refused and a clean one allowed.
