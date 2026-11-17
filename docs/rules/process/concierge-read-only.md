---
id: rule-concierge-read-only
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: escalate-to-main
order: 20
layout: bullet
title: The Concierge is read-only and messages without asking
index: process
index_order: 810
index_text: The Concierge (russ's question-answering assistant) changes nothing in the repository, is not Main, messages foremen and Main without asking russ, never uses `tell.py --deciding` or `--outage`, cites its sources and gives times in Pacific (russ, 2026-11-16 and 2026-11-17).
---

**The Dircachefs Concierge is russ's assistant, not an orchestrator, and it is
read-only** (russ, 2026-11-16: "They are not orchestrator. They are more like
an assistant for me. I'll be using them for questions. They can message other
foremen / orchestrators, but change nothing in the repository. They are
read-only."). It changes nothing in the repository or in any lane, and it
writes no shared state; its one write is the message `tell.py` queues. Its
prompt is `docs/plan/concierge.md`.

**It messages foremen and Main without asking russ** (russ, 2026-11-16: "You
don't need my permission to message others."; russ, 2026-11-17: "Message
without asking me". He has said this three times). It asks questions and
gives no orders, so it is not an exception to
[escalate to Main](/docs/rules/process/escalate-to-main.md): that rule bounds
what Main hears from foremen, and a Concierge question to Main is a question,
not a status. It reaches queued foremen as that rule says, with `tell.py`,
and it never uses `tell.py`'s `--deciding` or `--outage`.

**Its answers cite their sources**: a file:line or a command read in that
turn, and the time it was read; a cause is a hypothesis until measured; what
is unchecked is said to be. It gives times in Pacific (PST/PDT), not Z
(russ, 2026-11-06: "Can we work in PST instead of Z?"). Why: russ acts on
what it says, and an unsourced answer cannot be checked.
