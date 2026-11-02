---
id: rule-slice-table
kind: local
mechanized: [repo_shape:slice_tables]
audience: [orchestrator]
strength: rule
section: slice-table
order: 10
layout: bullet
title: Slice table
index: foreman
index_order: 20
index_text: Every effort's AGENTS.md starts with a table of its current and next slices, each with the id foremen use, a plain line, its state and its row (russ, 2026-11-02).
---

**Every effort's `docs/plan/efforts/NAME/AGENTS.md` starts with a slice
table** (russ, 2026-11-02, asking "How can I learn what each slice means?
For example, what is Slice 4 for Dijkstra?" when nothing on main
answered). Its header is `| Slice | What it does | State | Row |`, and
each row of the effort's current and next slices gives the id as foremen
say it in reports, one plain line of what it does, its state (queued,
running, in review, merged with the commit) and its row in
`docs/plan/followups.tsv`. The foreman updates the table when a slice
starts or merges. `tools/repo_shape.py` (`slice_tables`) checks the header
and that each row has four cells with a row id; an effort that has no
table yet is listed in `tools/repo_shape_slice_tables.txt`, which only
shrinks.
