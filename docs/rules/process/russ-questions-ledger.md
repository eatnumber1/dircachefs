---
id: rule-russ-questions-ledger
kind: local
mechanized: none
audience: [author, orchestrator]
strength: rule
section: russ-questions-ledger
order: 10
layout: block
title: Every question to russ has a row
index: process
index_order: 402
index_text: Every question put to russ gets a follow-up row first, by whoever asks, closed with his words (russ, 2026-12-04).
---

russ, 2026-12-04, as Main relayed it, on where open questions go now that
they come to Main and not to a dashboard table: "Yes, but you should keep
a ledger so they're not lost".

- Whoever puts a question to russ, an agent or Main relaying it, first
  commits a row for it under `docs/plan/followups/`, and then asks; the
  row lands like any other. The row is the ledger: a question asked in
  conversation alone is lost when the session ends.
- The row has owner `russ`. Its `what` starts with
  `russ asks (YYYY-MM-DD HH:MM): ` and the question, then names the asker,
  the options and, where there is one, the provisional ruling
  ([questions and rulings](/docs/rules/process/questions-and-rulings.md)).
  Its status is `open`, or `open: partial: <text>` when russ has answered
  part of it.
- When russ answers, the row closes with the status
  `done: answered YYYY-MM-DD HH:MM: <his words>`, quoted verbatim, and
  whatever the answer changes is carried out under its own row or step.
- This form is the one `tools/agents/README.md` gives for russ's questions
  (the `questions` section). A status word other than empty, `open` or
  `done` is neither open nor done to `tools/agents/followups.py`, so a
  question row does not use one.

Reasoning: a follow-up row is already the repository's record of work
that must not be lost (row F1363). It is checked by `followups.py` and
`tools/repo_shape.py` as it is, so the ledger needs no new tool or file
kind (Main's proposal, 2026-12-04). Its open rows are russ's open
questions; `followups.py owned russ` (row F1283) is to list them.
