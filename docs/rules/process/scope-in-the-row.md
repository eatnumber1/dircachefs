---
id: rule-scope-in-the-row
kind: local
mechanized: none
audience: [author, orchestrator, correctness, rules]
strength: rule
section: reviewed-slices
order: 30
layout: block
title: A finding that widens a change's scope widens its row
index: process
index_order: 103
index_text: When a review finding pulls a new invariant or file into a change's scope, the author adds it to the change's row in the same fold, so a search of rows for that file finds it (Main's ruling, 2026-12-02, row F1334).
---

**A finding that widens a change's scope widens its row** (Main's ruling,
2026-12-02, row F1334, not russ's words: "when a review finding pulls a new
invariant or file into a change's scope, the author adds it to the change's
row in the same fold, so a search of rows for that file finds it"). Main
ruled it from the overlap of rows F1029 and F1305 found that day, a gap
Lamport named.

The fold that fixes such a finding also edits the change's row under
`docs/plan/followups/`, naming the invariant or the file by path, in the
same commit as the fix or in a commit of the same round. A finding that
only corrects work already in the row's scope needs no row edit. A
reviewer who finds a fold that widened the scope and left the row alone
raises a finding. This paragraph is the author's reading of Main's words
(Church's, 2026-12-02).
