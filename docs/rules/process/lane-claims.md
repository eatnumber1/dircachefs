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
index_text: A coordinator claims a lane in `~/.cache/dcfs/lane-owners.md` before using it and records its return; a lane with an open claim is never taken without its owner's or Main's word (russ, 2026-11-18: "Remind foremen to use the lane ownership tracking file."; the rule's form is Main's, message 696).
---

**Before a coordinator (Main or a foreman) uses a lane, it claims it in
`~/.cache/dcfs/lane-owners.md`** (russ, 2026-11-18: "Remind foremen to use the
lane ownership tracking file."). The rest is Main's form (message 696, after
Main's owner rule of 2026-11-09): when the work is done the coordinator
records the lane's return, and a lane with an open claim is never taken
without its owner's or Main's word. A claim is one line of one form,
`| lane | owner | followups row | branch | claimed at | returned at |`, with
`returned at` empty while the claim is open; a free lane is one with no open
claim, among those
[numbered, trusted lanes](/docs/rules/process/numbered-trusted-lanes.md)
names. Claiming is the coordinator's duty only: a worker uses the lane its
brief names ([stay in lane](/docs/rules/process/stay-in-lane.md)) and neither
reads nor writes the file.

The file is an exception to
[repo is the notebook](/docs/rules/agents/repo-is-the-notebook.md), and this
rule is what makes it one: it is live state that every coordinator on this
machine reads and writes across lanes, which a file changed only through
review cannot be. What must last goes in the followups row.

Why: two coordinators have started work in one lane. On 2026-10-24 a foreman
checked out a step branch over a running job in lane-8 (row F87); on
2026-10-26 Main gave lane-2 to two foremen at once, and one's run switched the
lane under the other's merge gate (row F193). Both rows ask for a record
coordinators write and check before using a lane. On 2026-11-09, as lanes were
lent between foremen, Main wrote the owner rule into the file ("no lane changes
hands without a row here first"); Main's entries there that day record lane-4
found mid cherry-pick and not lent (the file, not the repository, holds them).
With lanes 1 to 200 trusted and every foreman told to run in parallel (Main,
message 695), the claim is how two coordinators avoid starting work in the
same lane.

Mechanized: none yet. Lamport's lane-lease row (F1135, Main's message 708; not
yet filed) is to make the claim a lease a tool takes and checks; it supersedes
the lane-claim parts of rows F87 (foreman refuses a busy lane) and F193 (a
claims record foremen write and check).
