---
id: rule-daemon-crash-safe
kind: local
mechanized: none
audience: [author, protocol, correctness]
strength: rule
section: daemon-crash-safe
order: 10
layout: block
title: A daemon crash
index: protocol
index_order: 120
index_text: A daemon crash leaves the database at its last commit; a power loss leaves a prefix, and recovery re-probes what the dirty set names.
---

After a crash of dcfs, the database must hold the last committed state. After a
crash of dcfs, the effect of each finished backing syscall must stay.

<!-- background -->

After a daemon crash the database is exactly its last committed state
(every commit reached the WAL with `write(2)`, which the page cache keeps),
and every backing syscall that returned is kept. Each mutation is
therefore safe at every commit boundary: between phase 1 and phase 3 the
affected records read `unknown` and are re-read on demand.
