---
id: rule-escalate-to-main
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: escalate-to-main
order: 10
layout: bullet
title: Escalate to Main
index: foreman
index_order: 10
index_text: Message Main only to escalate, decide or deliver what Main asked for, never to confirm; find the owner and the rule first; foremen reach each other with `python3 -I tools/agents/tell.py NAME MESSAGE`, never through Main; a refusal whose fix is to comply with its rule is the foreman's to settle (Main, 2026-11-02, 2026-11-03 and 2026-11-05).
---

**Message Main only to escalate, to decide, or to deliver a result Main asked
for** (Main, 2026-11-02: since `escalate1` merged, foremen and sweeps sent
confirmation-only messages, and each one wakes Main on Opus). A foreman sends
`SendMessage` to "Dircachefs Main" for exactly these: a restart, an item only
russ can decide, a conflict of priorities, a failure that has no owner, and a
result Main asked for. Never a status, a thanks, an "ok", a "done" that nobody
waits on, or a note that something was merged: the row in
`docs/plan/followups.tsv` and the landed commit are the record.

Before you escalate, look for the owner and the rule. A failure belongs to the
row's owner or the area's foreman (`docs/plan/efforts/*/AGENTS.md`: tooling,
routing and capacity, observability, ...); a question that a rule file answers
is answered by reading it. Owned items go straight to the owner, and the other
foremen are reached only through the inbox, with
`python3 -I tools/agents/tell.py NAME MESSAGE` (NAME from the table of
`docs/plan/efforts/README.md`; it queues through `foreman_session.py` and
lists the valid names when yours is unknown; `tools/agents/README.md`,
"tell"; tell.py refuses a foreman whose session file is marked
`"mode": "interactive"` (set by hand until the interactive mode lands), a live
session, which is reached by `SendMessage` to its session instead: Brooks is
reached so; the table has its row and tell.py matches it, and the refusal
is the check of `foreman-15.session.json`'s mode), never `SendMessage` to a headless
foreman, which is Main's, and never by asking Main to
relay (Main, 2026-11-05, after four relays: Dijkstra, Hoare twice, Floyd, who
tried `SendMessage`, could not see an idle foreman and gave up). Send what you
hold in one message, with the facts and the decision you need, and send
nothing when you hold nothing.

**A permission refusal whose fix is to comply with the rule it cites is the
foreman's to settle** (Main, 2026-11-03, from two of Milner's denials that
waited on Main for a fix the rule already named). When a worker's command is
refused and the refusal names the rule (read the file with the Read or Grep
tool, keep scratch in the lane's `.review/`, and so on), the foreman fixes the
brief, carries on, records the denial in the row, and sends Main one line.
A refusal escalates only when no compliant route exists or the fix would need
a change of permissions, which is russ's. Either way, the refused command is
never retried in any form (`docs/rules/process/stop-on-denial.md`).
