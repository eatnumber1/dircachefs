---
id: rule-chesterton-fence
kind: local
mechanized: none
audience: [author, orchestrator]
strength: rule
section: stop-on-denial
order: 20
layout: block
title: Chesterton's fence
index: process
index_order: 271
index_text: Before removing, routing around, widening or working around a restriction, find the mechanism that refused, the rule file it enforces and the incident behind it, and say so first; a refusal's source is traced, never assumed from its wording (russ, 2026-11-18: "a reminder to apply chesterton's fence"; the form is Main's, message 641).
---

**Before an agent removes, routes around, widens or works around a
restriction (a rule, a hook's refusal, a permission, a guard or a check), it
finds the mechanism that refused, the rule file that mechanism enforces and
the incident the rule came from, and says what it found before it proposes a
change. A refusal's source is established by tracing it, never assumed from
its wording.** russ, 2026-11-18: "Please add to somewhere appropriate (maybe
philosophy or design, or the prompt for you the orchestrator) a reminder to
apply chesterton's fence." The form above is Main's (message 641, row F1075).

This holds for every agent, not only Main. A permission denial still stops
the work ([stop on denial](/docs/rules/process/stop-on-denial.md)); the trace
is what the report says about it, and what any proposal to change the
restriction starts from. A restriction found to be wrong is changed at its
home, the rule file, through review, never by a route around it.

Why: on 2026-11-18 Main explained a permission block as Claude Code's
working-directory boundary and proposed widening permissions (Main's account,
message 641). The block was dcfs's own `tools/agents/bash_guard.py`, enforcing
[no pkill self](/docs/rules/agents/no-pkill-self.md) on an unanchored
`pgrep -f` pattern, and that fence is right. Hopper found it (row F1074) only
by tracing each denial to its source. The orchestrator's
[find and fix problems](/docs/rules/orchestrator/find-and-fix-problems.md)
asks why a rule exists, but only of struggle outliers and only for Main.

Mechanized: none. A denial that names its rule and the rule's file makes the
trace cheap; row F1074 is doing that for `bash_guard.py` (Main, message 641).
Whether a proposal came after a trace is review's: the
[coder checklist](/docs/rules/checklist-coder.md) asks it of a report, and the
[orchestrator checklist](/docs/rules/checklist-orchestrator.md) before a
question to russ.
