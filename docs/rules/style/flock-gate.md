---
id: rule-flock-gate
kind: local
mechanized: //tools:flock_users_test
audience: [author, style-review, correctness, protocol]
strength: rule
section: 1.8
order: 50
layout: bullet
title: A cache database is locked through InstanceLock
index: code
index_order: 180
index_text: A cache database is locked only through `InstanceLock`; flock(2)'s users are a golden list (orchestrator ruling, 2026-10-21, under russ's "add a single source of truth for the lock").
---

Lock a cache database only through `InstanceLock` (`dcfs/instance_lock.h`);
the direct dependents of `//dcfs:syscalls_flock` are the list
`dcfs/flock_users.txt`, and a new one is a reviewed edit.

<!-- background -->

**A cache database is locked only through `InstanceLock`** (orchestrator
ruling, 2026-10-21, from the 26.46 reviews, under russ's "add a single
source of truth for the lock"). `dcfs/instance_lock.h` is the one
definition of what a new instance needs from the one before it: the daemon
and fsck.dcfs take the lock through it, and the umount helper waits for it
through it, so the helper cannot wait on anything but what the next start
checks. `flock(2)`'s wrapper is its own target, `//dcfs:syscalls_flock`, and
`//tools:flock_users_test` compares its direct dependents with
`dcfs/flock_users.txt`: in production code `instance_lock` and the umount
helper's lock files; a new dependent is a reviewed edit.
