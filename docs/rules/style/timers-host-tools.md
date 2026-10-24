---
id: rule-timers-host-tools
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.11
order: 30
layout: bullet
title: Host-side tools get no timer exemption
---

**No blanket exemption for host-side tools** (orchestrator's ruling,
2026-10-16, from the first per-step style review): the rule applies to
scripts and tools under `tools/` too; a poll there passes the same
"cannot signal" test, with the comment saying what cannot signal and what
the interval bounds. Example: `tools/agents/gemini_watchdog.py` polls
because a stall is the absence of activity, which no event reports.
