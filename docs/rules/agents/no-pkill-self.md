---
id: rule-no-pkill-self
kind: local
mechanized: //tools/agents:bash_guard_test
audience: [author]
strength: rule
purpose: Such a pattern matches your own command line, so it kills your own shell.
who: [everyone]
applies_when: You are about to use pkill or pgrep.
section: no-pkill-self
order: 10
layout: bullet
title: No pkill self
index: process
index_order: 330
index_with: no-polling-loops
---

Never `pkill -f` / `pgrep -f` with a pattern that also appears in your
own command line: it matches (and kills) your own shell. Prefer
`pgrep -f '^bazel\(name\)'` anchored patterns or kill by PID.
