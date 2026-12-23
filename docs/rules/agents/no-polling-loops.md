---
id: rule-no-polling-loops
kind: local
mechanized: [repo_shape:waiting_loops, //tools:banned_symbols_test, //tools/agents:bash_guard_test]
audience: [author]
strength: rule
purpose: About 90 orphaned loops, each waiting on a pattern that matched itself, were found on 2026-10-07.
who: [everyone]
applies_when: You wait for something to finish, or write a loop that waits.
section: no-polling-loops
order: 10
layout: bullet
title: No polling loops
index: process
index_order: 320
index_text: No polling loop in checked-in code; no `pgrep -f` or `pkill -f` of your own pattern (russ, 2026-10-20: "Polling loops are only banned in checked-in code. Agents may use polling loops while working on a change.").
---

No polling loop in checked-in code (agents may poll while working on a
change), and no `pgrep -f` or `pkill -f` of your own pattern.

<!-- background -->

No polling loop in checked-in code; no `pgrep -f` or `pkill -f` of your own
pattern. russ, 2026-10-20: "Polling loops are only banned in checked-in
code. Agents may use polling loops while working on a change." About 90
orphaned background loops, each waiting on a pattern that matched its own
command line, were found on 2026-10-07.

Mechanized: `repo_shape:waiting_loops` (checked-in loops),
`//tools:banned_symbols_test` (sleep and timers in the daemon) and
`//tools/agents:bash_guard_test` (`pkill -f` of your own pattern).
