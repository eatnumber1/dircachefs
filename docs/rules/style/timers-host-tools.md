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
index: code
index_order: 240
index_text: Host-side tools get no blanket exemption from the timer rule (orchestrator ruling, 2026-10-16).
---

When an event sends a signal, a host tool must not poll. A poll of a host
tool must carry a comment.

<!-- background -->

**No blanket exemption for host-side tools** (orchestrator's ruling,
2026-10-16, from the first per-step style review): the rule applies to
scripts and tools under `tools/` too; a poll there passes the same
"cannot signal" test, with the comment saying what cannot signal and what
the interval bounds.
