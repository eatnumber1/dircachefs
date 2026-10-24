---
id: rule-style-review-decides
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: style-review-decides
order: 10
layout: bullet
title: Style review decides
index: process
index_order: 260
index_text: The orchestrator and the style reviewer decide style questions; russ is asked rarely (russ, 2026-10-10).
---

**Style review: the orchestrator decides, russ is asked rarely** (russ,
2026-10-10, after the first batch of six: "Use the style guidance you
have, and if something's really unclear, I need more context than these
questions are giving me. Use your judgement, but you're bringing me too
many style questions at the moment"). Every phase-25 step, and any step
whose diff is mostly shape rather than behaviour, gets a
`dcfs-style-reviewer` pass before merge. Its report separates findings
(violations of written rules) from numbered questions. The orchestrator
answers the questions itself from `docs/style.md`, the catalogue and
the rulings russ has already given, writes each answer as a new or changed
rule file under `docs/rules/style/` (a dated sentence marked
"orchestrator's ruling" rather than russ's words), runs
`bazel run //tools:rules_gen -- --write`, and has the building agent
apply it. A question goes to russ only when the guide and his prior rulings
cannot settle it, it will recur, and the two answers lead to materially
different code; then it goes with full context (the whole function, both
versions as code, what each costs, where else the choice shows up), one at a
time, not in batches. russ reads the dated rulings in `docs/style.md`
(generated) at his leisure and overrides any he disagrees with.
