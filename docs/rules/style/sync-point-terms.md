---
id: rule-sync-point-terms
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.9
order: 110
layout: bullet
title: Sync-point terms
index: style
index_order: 530
index_text: Sync-point terms (russ, 2026-10-18: "fsync _is_ a sync point, just not a syncfs point.").
---

`FSYNC` is a sync point. `FSYNCDIR` is a sync point. The name of an
interruption point must state the place of the interruption point.

<!-- background -->

**Sync-point terms** (russ, 2026-10-18,
"Sorry, what? fsync _is_ a sync point, just not a syncfs point."). `FSYNC`
and `FSYNCDIR` are sync points, "a file's sync point", and run no syncfs;
the periodic one, which the sync timer or a request starts, is "the periodic
sync point" (it runs no syncfs either since row F3061; "a program's sync",
`DCFS_IOC_SYNC`, does). An interruption point's
name says where it is, not which operation owns it (russ, 2026-10-18, "Huh?
Why not 'an fsync's interrupt point'?", then "Do it."): "a create's
syscall", "an fsync's syscall".
