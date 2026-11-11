---
id: rule-followups-file
kind: local
mechanized: repo_shape:followups_shape
audience: [orchestrator]
strength: rule
section: followups-file
order: 10
layout: block
title: Followups file
index: process
index_order: 740
index_text: Promises and deferrals go into docs/plan/followups/, not memory; recommendations get a decision each (russ, 2026-10-23).
---

Every promise, deferral or "after X, do Y" goes into `docs/plan/followups/`
the moment it is made, instead of being remembered (russ, 2026-10-23: "put in
processes so you don't have to always remember everything"). Each row is its
own file, named by its id: row F12 is `docs/plan/followups/F12.tsv`, one line
of six tab-separated fields (id, date, owner, trigger, what, status), and a
new row takes the number `dashboard_lanes.py f-number allocate` issues (russ,
2026-11-11: "The followups.tsv is a major problem. It keeps causing issues.
Break it up into multiple files right now."; the single file's union merges
let a stale copy delete other branches' rows, F853). The orchestrator reads the
rows at the start of every session and before ending a turn; a foreman (a
`foreman.py` session that runs steps;
[foreman names](/docs/rules/process/foreman-names.md)) works the rows that
name it and closes them with the merge hash. A report that
recommends something (a survey, a review) ends with a decision on each
recommendation, recorded in the report and, when adopted, as a plan entry.

A trigger is machine-checked where it can be: `merged:STEP` fires when a
commit on main has a subject starting with the step, `closed:ID` when row ID
is done, and `date:YYYY-MM-DD` on that day; any form may end in a note in
parentheses, and any other trigger is free text that never fires.
`tools/agents/followups.py fired` lists the open rows that fired; the
dashboard shows them first, by owner, and wakes the orchestrator once, through
`~/.config/dcfs/wake-orchestrator.sh`, for the fired rows it owns (russ,
2026-10-24: "Agreed to do your recommendations for missing
triggers."). `repo_shape` checks each file's shape and its name.
