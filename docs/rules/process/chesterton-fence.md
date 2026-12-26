---
id: rule-chesterton-fence
kind: local
mechanized: none
audience: [author, orchestrator]
strength: rule
section: chesterton-fence
order: 10
layout: block
title: Chesterton's fence
index: process
index_order: 271
index_text: Before proposing to remove, widen or change a restriction, find the mechanism that enforces it, the rule file it enforces and that rule's reasoning, and say what was found in the proposal; a refusal's source is traced, never assumed from its wording, and what cannot be traced is named "not traced" (russ, 2026-11-18: "a reminder to apply chesterton's fence"; the form is Main's, row F1075).
---

Before an agent proposes a change to a restriction, the agent must find the
mechanism, the rule and the reason of the restriction. The proposal must name
each untraced part. An agent must fix a wrong restriction in the file of the
restriction.

<!-- background -->

**Before an agent proposes to remove, widen or change a restriction (a rule, a
hook's refusal, a permission, a guard or a check), it finds the mechanism that
enforces it, the rule file that mechanism enforces and that rule's reasoning,
and says what it found in the proposal. A refusal's source is established by
tracing it, never assumed from its wording; a part that cannot be traced is
named "not traced", never guessed.** russ, 2026-11-18: "Please add to
somewhere appropriate (maybe philosophy or design, or the prompt for you the
orchestrator) a reminder to apply chesterton's fence." The form above is Main's
(row F1075).

It holds for authors as well as for the orchestrator (Main's reading, row
F1075). A report that proposes to change the restriction carries the trace, and
the proposal starts from it. A restriction found to be wrong is changed at its
home (its rule file, or the mechanism's own configuration where no rule file
governs it) through review, never by a route around it.

Why: on 2026-11-18 Main explained a permission block as Claude Code's
working-directory boundary and proposed widening permissions. The block was
dcfs's own `tools/agents/bash_guard.py`, enforcing
[no pkill self](/docs/rules/agents/no-pkill-self.md) on an unanchored
`pgrep -f` pattern, and that fence is right; it was found only by tracing each
denial to its source (Main's account, row F1075).

Mechanized: none. A denial that names its rule and the rule's file makes the
trace cheap. Whether a proposal came after a trace is review's: the
[coder checklist](/docs/rules/checklist-coder.md) asks it of a report.
