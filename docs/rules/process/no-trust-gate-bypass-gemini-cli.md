---
id: rule-no-trust-gate-bypass-gemini-cli
kind: local
mechanized: none
audience: [orchestrator, author, correctness]
strength: rule
section: no-trust-gate-bypass
order: 20
layout: bullet
title: The Gemini CLI may skip its trust prompt
index: process
index_order: 414
index_text: The Gemini CLI may run with `--skip-trust` (russ, 2026-11-07: "You may use --skip-trust"); an exception for that CLI only, and Claude Code's lane trust stays russ's.
---

**The Gemini CLI may run with `--skip-trust`** (russ, 2026-11-07: "You may
use --skip-trust"; his message wrote the two hyphens as one dash), the flag
that skips its directory-trust prompt (`gemini --help`, Gemini CLI 0.63.0:
"Trust the current workspace for this session"). It is for Erlang's Gemini
CLI backend. The exception is scoped: it applies to the Gemini CLI only.
Claude Code's trust of a lane stays russ's, given by him in person as
[no way around the trust prompt](/docs/rules/process/no-trust-gate-bypass.md)
says.
