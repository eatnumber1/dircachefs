---
id: rule-lane-claims
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: numbered-trusted-lanes
order: 20
layout: block
title: Claim a lane before using it
index: process
index_order: 152
index_text: A coordinator claims a lane with a row in `~/.cache/dcfs/lane-owners.md` before using it and records its return; a lane another row holds is never taken without its owner's or Main's word (russ, 2026-11-18: "Remind foremen to use the lane ownership tracking file."; the rule's form is Main's, message 696).
---

**Before a coordinator (Main or a foreman) uses a lane, it claims it with a row
in `~/.cache/dcfs/lane-owners.md`, and when the work is done it records the
lane's return there; a lane another row holds is never taken without its
owner's or Main's word** (russ, 2026-11-18: "Remind foremen to use the lane
ownership tracking file."). The form is Main's (message 696): the claim names
the lane, the owner, the row, the branch and the time. A worker uses the lane
its brief names ([stay in lane](/docs/rules/process/stay-in-lane.md)), so its
coordinator's claim covers it. The file lives outside the repository, beside
the other coordination files in `~/.cache/dcfs/`, and every coordinator on this
machine appends to it. A free lane is one no open row holds; the trusted lanes
are those
[numbered, trusted lanes](/docs/rules/process/numbered-trusted-lanes.md) names.

Why: the practice lived only in messages. Main's owner rule of 2026-11-09 (the
file's entry that day: "no lane changes hands without a row here first") came
as lanes were lent between foremen; that day lane-4 was found mid cherry-pick
just before it was to be lent, and was not. With lanes 1 to 200 trusted and
every foreman told to run in parallel (Main, message 695), the claim is how two
coordinators avoid starting work in the same lane.

Mechanized: none yet. Lamport's lane-lease row (F1135) is to make the claim a
lease a tool takes and checks.
