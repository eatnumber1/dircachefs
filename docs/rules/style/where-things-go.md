---
id: rule-where-things-go
kind: local
mechanized: none
audience: [author, style-review, fact-check]
strength: rule
section: 7
order: 10
layout: bullet
title: Where things go
index: style
index_order: 650
index_text: Docs: decisions go in design.md, behavior in README.md, plan files belong to the orchestrator.
---

**Where things go.** Decisions and reasons: `docs/design.md`. User-facing
behavior and limitations: `README.md` (also the source of the `dcfs(8)`
man page). Test usage: `test/qemu/README.md`. A pin: its
`third_party/<name>/README.md`. Plan, log, status: `docs/plan/`. The
implementing agent writes its own step's "As built" notes in that
step's phase file; everything else in `docs/plan/` (status, log, other
steps, ledger) is the orchestrator's or its bookkeeping clerk's, and an
agent reports what else it needs.
