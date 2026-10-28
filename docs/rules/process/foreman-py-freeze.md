---
id: rule-foreman-py-freeze
kind: local
mechanized: none
audience: [author, orchestrator]
strength: rule
section: foreman-py-freeze
order: 10
layout: block
title: Freeze foreman.py
index: process
index_order: 495
index_text: tools/agents/foreman.py is frozen: fixes only. Every new foreman feature is written in the C++ foreman (F187), not added to foreman.py (russ, 2026-10-28: "You make the call", delegated to Main).
---

**`tools/agents/foreman.py` takes fixes only; new foreman features go in the
C++ foreman (F187).** russ, 2026-10-28, delegated the call to Main: "You make
the call." Main's reasoning: every Python feature added to `foreman.py` is more
code to port to the C++ foreman. This narrows F187's general rule (russ,
2026-10-25: existing Python tools may grow) for this one tool. A change to
`foreman.py` is a fix to behaviour that is already there; anything new is
written in the C++ foreman. Row F267 in `docs/plan/followups.tsv` tracks it.
