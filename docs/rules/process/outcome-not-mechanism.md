---
id: rule-outcome-not-mechanism
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: outcome-not-mechanism
order: 10
layout: bullet
title: The outcome, not the mechanism
index: process
index_order: 417
index_text: A problem is reported solved only when its outcome is observed against the intent, not when the parts of its mechanism have merged; a mechanism not yet deployed is named as such (russ, 2026-10-31).
---

Before an agent reports a fix, the agent must observe the outcome of the fix.

<!-- background -->

**A problem is reported solved when its outcome is observed, not when its
mechanism merges** (russ, 2026-10-31: "I thought the namespaces were supposed
to prevent foremen from dirtying main."). The lane launcher had merged and
Main reported P2 (lane containment) solved, but no agent ran inside it, and
a stray command dirtied main. The observation tests the intent (a
sandboxed process running; a stray write failing with `EROFS`), and a
mechanism that has merged but is not deployed is reported as not deployed.
This applies [report only what you
observed](/docs/rules/process/report-only-observed.md) to a claim that
something is fixed.
