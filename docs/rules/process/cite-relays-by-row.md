---
id: rule-cite-relays-by-row
kind: local
mechanized: none
audience: [author, orchestrator, rules, correctness, fact-check]
strength: rule
section: questions-and-rulings
order: 20
layout: block
title: A relay of Main's is cited by its row and date
index: process
index_order: 401
index_text: A relay of Main's, russ's words or Main's own, is cited by its date and the row or committed file that records it, never by message number, since each coordinator's inbox numbers its own messages (Main, 2026-11-22, row F1224).
---

**A relay of Main's is cited by its date and the row or committed file that
records it, never by message number.** Each coordinator's inbox numbers its
own messages (`tools/agents/foreman_session.py`, `STATE.seq`), so one relay
reaches each reader under a different number, and a reader of the
repository finds none of them. A rule source, a row or a note that quotes
russ's words relayed by Main, or Main's own words, gives the date and the
row (`docs/plan/followups/F<n>.tsv`) or committed file that records them,
and marks Main's words as Main's, for example "Main's, 2026-11-21, row
F1203, not russ's words". A message number already in a sentence stays
until a change otherwise touches that sentence; a row's trigger column,
its provenance, is left alone unless the change otherwise touches it. A
check that the count of `Main <number>` in rule files, rows and notes
never grows, a ratchet like `tools/repo_shape_attributions.txt` in
`tools/repo_shape.py`, is row F1225 (Main, 2026-11-22, row F1224, not
russ's words).
