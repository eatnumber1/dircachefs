---
id: rule-read-line-covers-scope
kind: local
mechanized: none
audience: [correctness, style-review, rules, orchestrator]
strength: rule
section: read-line-covers-scope
order: 10
layout: bullet
title: A verdict is recorded only when its READ line covers its scope
index: process
index_order: 267
index_text: Every deciding review seat ends its report with a READ line naming each file and the line ranges it read, and a coordinator records the seat's verdict only when that line covers the seat's scope (for a correctness or style seat, the whole delta since the last reviewed tip, the whole branch diff, or, for a mechanical sweep the previous round read in full, only the delta since that round, and the brief's indexes; for a rules seat, every changed rule file and docs/philosophy.md in full, plus the changed hunks of the generated documents and citing files); a verdict that falls short is not recorded and the seat is run again (Main, 2026-12-07, row F1408: "seats repeatedly gave verdicts after reading part of the diff").
---

**A verdict is recorded only when its READ line covers its scope** (Main's
rule of 2026-12-07, row F1408). Every deciding review seat ends its report
with a READ line that names each file it read and the line ranges it read.
A coordinator records a seat's verdict only when that READ line covers the
seat's scope:

- for a correctness or style seat, the whole delta since the last reviewed
  tip, the whole branch diff (for a mechanical sweep the previous round
  read in full, only the delta since that round) and the indexes its brief
  names;
- for a rules seat, every changed rule file and `docs/philosophy.md` in
  full, plus the changed hunks of the generated documents and of any file
  that cites those rules
  ([rules review](/docs/rules/process/rules-review.md)).

A verdict whose READ line falls short of its scope is not recorded; the
seat is run again. Why (Main, 2026-12-07, row F1408): "seats repeatedly
gave verdicts after reading part of the diff. Cases from 2026-12-07:
F1296's correctness seat stopped at line 175 of the branch diff, F818's
correctness seat skipped the protocol index, and F1073's correctness seat
read about 360 of 20k lines. A recorded verdict lets a change land, so
every author depends on what the seat actually read." A recorded verdict
is what land needs ([step review](/docs/rules/process/step-review.md)). No
check reads the READ line yet: `tools/agents/review_verdict.py` records a
verdict from its flags or a run directory and does not compare a report
with a scope; until a check does (row F1408), the coordinator compares
them by hand.
