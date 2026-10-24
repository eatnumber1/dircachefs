---
id: rule-no-polling-loops
kind: local
mechanized: none
audience: [author]
strength: rule
section: no-polling-loops
order: 10
layout: bullet
title: No polling loops
index: process
index_order: 320
index_text: Polling loops are banned only in checked-in code (russ, 2026-10-20: "Polling loops are only banned in checked-in code. Agents may use polling loops while working on a change."). Never leave an orphaned background loop, and no `pkill -f` of a pattern in your own command line.
---

Polling loops are only banned in checked-in code. Agents may use polling
loops while working on a change (russ's words). What stays forbidden is
leaving an orphaned background loop: one that outlives its run, or whose
pattern matches its own command line (`while pgrep -f ...; do sleep`,
`until grep -q MARKER log; do sleep`), since the marker never arrives once
the run it waits for dies. About 90 such orphans were found on 2026-10-07.
