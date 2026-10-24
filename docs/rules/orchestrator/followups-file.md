---
id: rule-followups-file
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: followups-file
order: 10
layout: block
title: Followups file
index: process
index_order: 740
index_text: Promises and deferrals go into docs/plan/followups.tsv, not memory; recommendations get a decision each (russ, 2026-10-23).
---

Every promise, deferral or "after X, do Y" goes into
`docs/plan/followups.tsv` (id, date, owner, trigger, what, status) the
moment it is made, instead of being remembered (russ, 2026-10-23: "put in
processes so you don't have to always remember everything"). The
orchestrator reads the file at the start of every session and before
ending a turn; a foreman (a `foreman.py` session that runs steps, once
called a sub-orchestrator; russ, 2026-10-23) works the rows that name it
and closes them with the merge hash. A report that recommends something
(a survey, a review) ends with a decision on each recommendation,
recorded in the report and, when adopted, as a plan entry.
