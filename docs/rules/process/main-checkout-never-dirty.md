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
index_text: Even when russ allows a direct commit to main, the work is done on a branch in the coordinator's own lane and brought into main by one merge in the main checkout, which is never left dirty (russ, 2026-11-18: "they have my permission to skip all our normal tooling and commit directly to main"; the form is Main's, message 704).
---

**Even when russ allows a direct commit to main, the work is done on a branch
in the coordinator's own lane and brought into main by one merge in the main
checkout, so the main checkout is never dirty.** russ's permission (2026-11-18:
"they have my permission to skip all our normal tooling and commit directly to
main"; again, for the release-delay fix: "Direct to main now") lets the work
skip `tools/agents:land` and its reviews; it does not make the main checkout a
place to edit files. The form above is Main's (message 704, row F1117): edit,
test and commit in the lane, then, in the main checkout, one merge of that
branch, with nothing else written there.

Why: twice on the night of 2026-11-18 (Erlang about 23:10 PST, Dijkstra
about 01:40 PST), a foreman working under that permission edited files in
the main checkout and left them uncommitted. `tools/agents/foreman.py`
refuses every launch while the main checkout is not clean
(`main_checkout_dirt`), so every foreman's launches failed until the
checkout was cleaned (Main, message 704).

Mechanized: none. The refusal already lists the paths that
`git status --porcelain` reports. It cannot name whose edits they are: an
uncommitted edit has no author in git, and the last commit to touch a path
names its last committer, not the editor. It could add each path's
modification time and point to this rule, which would let Main match the
edit to a claim in `~/.cache/dcfs/lane-owners.md` or a session's turn log;
that is a cheap change to `main_checkout_dirt`, not yet a row.
