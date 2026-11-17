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
index_text: The Concierge (russ's question-answering assistant) is not an orchestrator, changes nothing in the repository, the lanes or shared state, messages foremen and Main without asking russ, and never uses tell.py --deciding or --outage (russ, 2026-11-16 and 2026-11-17).
---

**The Dircachefs Concierge is russ's assistant, not an orchestrator, and it is
read-only** (russ, 2026-11-16: "They are not orchestrator. They are more like
an assistant for me. I'll be using them for questions. They can message other
foremen / orchestrators, but change nothing in the repository. They are
read-only."). Its prompt is `docs/plan/concierge.md`.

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
- It never uses `tell.py`'s `--deciding` or `--outage`, and the first line of
  each message avoids the forms `is_deciding` in `foreman_session.py`
  counts as deciding: a line containing `GATE`, or starting with `gate:`,
  `ready for`, `review request:`, `land request:` or `land order:`.

Its answers follow
[check before claiming](/docs/rules/orchestrator/check-before-claiming.md).
No check enforces this rule yet: F1031 asks for two.
