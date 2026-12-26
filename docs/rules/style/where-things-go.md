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
index_text: Docs: decisions go in design.md, behavior in manual.md and limitations.md, plan files belong to the orchestrator.
---

`docs/design.md` must hold each design decision. `docs/limitations.md` must
state each limitation. `docs/plan/` must hold the plan and the log.

<!-- background -->

**Where things go.** Decisions and reasons: `docs/design.md`. User-facing
behavior: `docs/manual.md`, and limitations: `docs/limitations.md`
(together the source of the `dcfs(8)` man page). What dcfs is, how to
build it and where the rest is: `README.md`, which stays short. Test
usage: `test/qemu/README.md`. A pin: its
`third_party/<name>/README.md`. Plan, log, status: `docs/plan/`. The
implementing agent writes its own step's "As built" notes in that
step's phase file; everything else in `docs/plan/` (status, log, other
steps, ledger) is the orchestrator's, and an
agent reports what else it needs.
