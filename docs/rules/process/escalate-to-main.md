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
index_text: Main hears only decisions needed, priority conflicts, russ-only items, restarts, ownerless failures and answers to Main's own questions, plus the observability foreman's exceptions-only digest; never an acknowledgement or progress; find the owner and the rule first; foremen reach each other with `python3 -I tools/agents/tell.py NAME MESSAGE`, never through Main; tell.py reaches, by name and through the inbox, every coordinator of the efforts table, background or interactive, a background one though `ListAgents` does not list it, and exits 4 when no reader of a live session runs; until every interactive coordinator session has restarted with the live reader's hooks (`docs/plan/notes/live-reader-hooks-2026-12-01.md`), a message that cannot wait goes on exit 4 by `SendMessage` to that live session; a refusal whose fix is to comply with its rule is the foreman's to settle (Main, 2026-11-02, 2026-11-03, 2026-11-05, 2026-11-06, 2026-11-24 and 2026-12-01; russ, 2026-11-06 and 2026-12-01).
---

**Main hears only decisions needed, priority conflicts, russ-only items,
restarts, ownerless failures and answers to its own questions, plus at most
one digest per check of the observability foreman (Lamport), sent only when
the check found an exception**
(russ, 2026-11-06: "Yes.", to Main's proposal as Main relayed it: "foremen
stop sending Main acknowledgements and progress; Main hears only decisions
needed, priority conflicts, russ-only items, restarts and ownerless failures,
plus one exceptions-only digest per Lamport check"; Main, 2026-11-02, before
it: since `escalate1` merged, foremen and sweeps sent confirmation-only
messages, and each one wakes Main on Opus). A foreman sends `SendMessage` to
"Dircachefs Main" for exactly these, and for an answer to a question Main put
to that foreman (Main, 2026-11-06: russ's "Yes." covered acknowledgements and
progress, not answers Main asked for). Never an acknowledgement, a progress
report, a status, a thanks, an "ok", a "done", or a note that something was
merged: the row in `docs/plan/followups/` and the landed commit are the
record. The digest is [route, do not
report](/docs/rules/process/routing-duty.md)'s. Why: messages to Main were
mostly status, and they pulled Main into operational fixes (Main, 2026-11-06).

Before you escalate, look for the owner and the rule. A failure belongs to the
row's owner or the area's foreman (`docs/plan/efforts/*/AGENTS.md`: tooling,
routing and capacity, observability, ...); a question that a rule file answers
is answered by reading it. Owned items go straight to the owner, and the other
foremen are reached only through the inbox, with
`python3 -I tools/agents/tell.py NAME MESSAGE` (NAME from the table of
`docs/plan/efforts/README.md`; it queues through `foreman_session.py` and
lists the valid names when yours is unknown; `tools/agents/README.md`,
"tell"), never `SendMessage` to a headless foreman, which is Main's, and
never by asking Main to relay (Main, 2026-11-05, after four relays: Dijkstra,
Hoare twice, Floyd, who tried `SendMessage`, could not see an idle foreman and
gave up). So tell.py reaches every coordinator of the table by name, through
its inbox, a coordinator running in the background included, though
`ListAgents` does not list it, and one russ talks to live
(`"mode": "interactive"`) too: that session's hooks read the same inbox, once
it has restarted with them, and act in no other session (russ, 2026-12-01,
relayed by Main, row F1299: "Yes, coordinators only"), and tell.py says
whether the session is woken to read the message, reads it when its turn ends,
or has no reader running (exit 4: the message stays queued). Row F1299
(`docs/plan/followups/F1299.tsv`) is Main's instruction that `tell.py NAME`
delivers to every coordinator and chooses the transport itself; it answers
russ's question of 2026-12-01, "Shouldn't messaging be using the inbox
anyway?", and `tools/agents/README.md`, "tell", gives the route and the
`--outage` options. The hooks are in `.claude/settings.json` (russ,
2026-12-04: "Yes go ahead and edit settings.json"), and an interactive session
runs them only once restarted, a step of
`docs/plan/notes/live-reader-hooks-2026-12-01.md`. Until every interactive
coordinator session has restarted, a send to one that has not exits 4, and a
message that cannot wait goes, after that exit 4, by `SendMessage` to that
live session, as before F1299 (Main, 2026-12-01, row F1299: "the SendMessage
fallback on exit 4 until the hooks are applied is fine"; a session has them
applied only once it has restarted with them, which is the reading of step 4
of the note, not Main's words). Once every one has restarted, that route
ends, and on exit 4 you say in your turn text that the message waits.
That tell.py reaches every foreman by name is Main's too (Main,
2026-11-24, row F1233: "The one-liner (that tell.py reaches every foreman by
name) goes to Church through the rules seat"; the prompt, in the author's
account: Dijkstra believed he could not reach Hamming or Erlang, since
`ListAgents` did not show them). Send what you hold in one message, with the
facts and the decision you need, and send nothing when you hold nothing.

**A permission refusal whose fix is to comply with the rule it cites is the
foreman's to settle** (Main, 2026-11-03, from two of Milner's denials that
waited on Main for a fix the rule already named). When a worker's command is
refused and the refusal names the rule (run the test through Bazel, keep
scratch in the lane's `.review/`, and so on), the foreman fixes the
brief, carries on and records the denial in the row; Main hears nothing
of it.
A refusal escalates only when no compliant route exists or the fix would need
a change of permissions, which is russ's. Either way, the refused command is
never retried in any form (`docs/rules/process/stop-on-denial.md`).
