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

Checked-in code must not contain a polling loop. An agent may run a polling
loop. The polling loop of an agent must check whether the awaited process
exists.

<!-- background -->

No polling loop in checked-in code; for `pgrep -f` and `pkill -f` of your own
pattern see [no pkill of yourself](/docs/rules/agents/no-pkill-self.md). A loop
that waits for a run also tests `kill -0 PID`, so that it ends when the run
dies. russ, 2026-10-20: "Polling loops are only banned in checked-in
code. Agents may use polling loops while working on a change." About 90
orphaned background loops, each waiting on a pattern that matched its own
command line, were found on 2026-10-07.

Mechanized: `repo_shape:waiting_loops` (checked-in loops),
`//tools:banned_symbols_test` (sleep and timers in the daemon) and
`//tools/agents:bash_guard_test` (`pkill -f` of your own pattern).
