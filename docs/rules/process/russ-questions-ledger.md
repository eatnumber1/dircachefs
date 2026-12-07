---
id: rule-russ-questions-ledger
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: questions-and-rulings
order: 30
layout: block
title: Every question to russ has a row
index: process
index_order: 402
index_text: Every question put to russ and left open has one follow-up row (russ, 2026-12-04, relayed by Main: "you should keep a ledger so they're not lost"; when a row is due, its form and its writer are not his words, row F1363).
---

russ, 2026-12-04, as Main relayed it (row F1363), answering Main's "One
open point: with the old questions table removed from the dashboard, where
do open questions go now? My answer: questions for you come to me and I
ask you. If nothing in the rules says so, he'll bring me options." ("he"
is Lamport; the "you" in russ's reply is Main): "Yes, but you should keep
a ledger so they're not lost".

(Main's proposal, 2026-12-04, and the marker form Main agreed to, row
F1363; not russ's words:)

- A question for russ is a follow-up row under `docs/plan/followups/`,
  with owner `russ`. Its `what` starts with
  `russ asks (YYYY-MM-DD HH:MM): ` and the question, then names the asker
  and the options. Its status is `open`, or `open: partial: <text>` when
  russ has answered part of it.
- When russ answers, the row closes with the status
  `done: answered YYYY-MM-DD HH:MM: <his words>`, quoted verbatim.
- The marker is the one `tools/agents/README.md` gives in its `questions`
  section.

(Church's reading, 2026-12-06, not russ's or Main's words, row F1363:)

- The `what` also names the provisional ruling, where there is one
  ([questions and rulings](/docs/rules/process/questions-and-rulings.md)).
- The marker serves both directions: a question russ asked is owned by
  the agent that answers it, with that answer in `done:`; a question to
  russ is owned by `russ`, answered in his words. The owner tells them
  apart. A status word other than empty, `open` or `done` is neither open
  nor done to `tools/agents/followups.py`, so a question row uses none.
- Whatever russ's answer changes is carried out under its own row or
  step, not in the question row.
- A question to russ that is still unanswered when the asker's turn ends
  has one row, committed before the turn of the agent that writes it
  ends, and landed like any other. The agent that first frames the
  question writes the row when it may write follow-up rows. One that may
  not (a read-only reviewer, which cannot commit, or a step's
  implementing agent, which writes only its step's "As built" notes
  under `docs/plan/`, [where things
  go](/docs/rules/style/where-things-go.md)) names the question in its
  report, and the agent that receives the report writes the row. Main,
  relaying it, cites the row and adds none. A question asked in
  conversation alone is lost when the session ends.
- A question settled from a ratified principle ([principle settles
  question](/docs/rules/process/principle-settles-question.md)) or no
  longer needed closes with the status
  `done: answered YYYY-MM-DD HH:MM: not russ's words: <text>`, the text
  saying who settled or dropped it, and why.

A check in `tools/agents/followups.py`'s parse, refusing an owner-`russ`
row whose `what` or status does not fit this form, is row F1379.

Reasoning: a follow-up row is already the repository's record of work
that must not be lost (row F1363). It is checked by `followups.py` and
`tools/repo_shape.py` as it is, so the ledger needs no new tool or file
kind (Main's proposal, 2026-12-04, row F1363). Its open rows are russ's
open questions; `followups.py owned russ` (row F1283) is to list them.
