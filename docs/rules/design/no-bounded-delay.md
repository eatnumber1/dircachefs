---
id: rule-no-bounded-delay
kind: local
mechanized: none
audience: [author, protocol, correctness]
strength: rule
section: no-bounded-delay
order: 10
layout: bullet
title: No bounded delay
index: protocol
index_order: 150
index_text: No design's correctness rests on another actor finishing within a bound, since "it's not actually bounded in reality" (russ, 2026-11-20); a clock may decide efficiency, never correctness (Brooks's reading, row F1157).
---

**No bounded delay.** No design is correct only if another actor finishes
within a bound of time: not the kernel's writeback of an inode, not a wakeup
or a signal, not a step of dcfs itself. russ, 2026-11-20, on SkipClear, a
candidate of step 25.28g's access-time model that is safe only if the kernel
has written an inode back before dcfs's next sync point (the bound it assumed
was the kernel's `dirty_expire_interval`, 30 s by default, without
`lazytime`): "I think I'd previously pushed you away from bounded delay
assumptions because it's not actually bounded in reality. The kernel or dcfs
or both can be slow such that the assumed bound is broken." So a design whose
safety needs such a bound is refused, however long the bound; its model may
not assume the bound to prove it. This is the design side of
[No timers](/docs/rules/style/no-timers.md), whose words are "If things are
slow, the system breaks": that rule keeps a wait from ending on a duration,
and this one keeps a design's correctness from resting on one.

In Brooks's reading (row F1157), a clock may decide efficiency, never
correctness: a design may use the time to choose when to do work, and stays
correct whatever the clock says. Step 25.28f's `"aged"` sync point is the
example: it fsyncs a file only once the file's change is older than the
kernel's writeback horizon, and the model leaves that test free
(`FsyncChoices` in `formal/dcfs_sync.tla`), so that every safety property
holds whatever the clock decides; only the dirty set's bound rests on the
clock (`formal/README.md`, `"aged"`).
