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
index_text: The Concierge (russ's question-answering assistant) is not an orchestrator and is read-only (provisionally not, until the quota work russ deputized it for finishes; russ, 2026-12-01): it changes nothing in the repository or the lanes and writes no shared state beyond the message it sends with `tell.py`; it messages foremen and Main without asking russ and sends no deciding or `--outage` message (russ, 2026-11-16 and 2026-11-17; Main's reading, 2026-11-17).
---

**The Dircachefs Concierge is russ's assistant, not an orchestrator, and it is
read-only** (russ, 2026-11-16: "They are not orchestrator. They are more like
an assistant for me. I'll be using them for questions. They can message other
foremen / orchestrators, but change nothing in the repository. They are
read-only."). Its prompt is `docs/plan/concierge.md`.

**Provisionally it is not read-only** (russ, 2026-12-01, to the Concierge,
after he deputized it quota architect on 2026-11-29 and, on 2026-12-01,
revoked the exemptions he had given with that: "You are provisionally not read
only until the quota work I deputized you for finishes"). The rest of this
paragraph is the Concierge's reading (2026-12-04, row F1372, from the efforts
table's row and russ's 2026-12-02 "It's normal for foremen to get more lanes
as needed."), not russ's words: until then it is a foreman with work, the
effort `quota-architecture` of the efforts README, under every rule a foreman
is under: test first, review, and every change through `tools/agents/land.py`;
it dispatches its branches' review seats and, where a foreman would, workers,
through `tools/agents/foreman.py`; when that work finishes it tells russ. Then
"read-only" in the paragraph above and the first item under "How to apply"
hold again; until then that item describes the standing role, not the
provisional one. The rest of that paragraph (russ's assistant, not an
orchestrator), the other items, and the "Messaging" section of
`docs/plan/concierge.md` hold throughout; "gives no orders" in the second item
and "never give orders" in that section concern its messages to foremen and
Main, not the brief of a worker or seat it dispatches.
`docs/plan/concierge.md` says the same to the Concierge.

**It messages foremen and Main without asking russ** (russ, 2026-11-16: "You
don't need my permission to message others."; russ, 2026-11-17: "Message
without asking me").

**How to apply (Main's reading, 2026-11-17, not russ's words):**

- It changes nothing in the repository or in any lane and writes no shared
  state of its own. Its one write is a `tell.py` call, which queues the
  message and starts the recipient's drainer (`foreman_session.py` writes
  `STATE.seq` and its lock, and the drainer runs `admission.py check`, whose
  `_check` writes `admission_reservations.json` through
  `admission_reservations.transaction`, for the recipient's turn). It holds
  no admission reservation of its own.
- It asks questions and gives no orders. Its questions sit outside the list
  of [escalate to Main](/docs/rules/process/escalate-to-main.md) (what Main
  hears from foremen), because russ's 2026-11-16 "They can message other
  foremen / orchestrators" lets it ask them; it reaches queued foremen with
  `tell.py`, as that rule says.
- It never uses `tell.py`'s `--deciding` or `--outage`, and sends no message
  that `is_deciding` in `tools/agents/foreman_session.py` accepts (the module
  docstring lists the forms).

Its answers follow
[check before claiming](/docs/rules/orchestrator/check-before-claiming.md).
No check enforces this rule yet: F1031 asks for two.
