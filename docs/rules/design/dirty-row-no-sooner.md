---
id: rule-dirty-row-no-sooner
kind: local
mechanized: none
audience: [author, protocol, correctness]
strength: rule
section: sync-points
order: 20
layout: block
title: A dirty row drives no sync before the kernel's own writeback
index: protocol
index_order: 145
index_text: A dirty row never drives a sync point's sync before the kernel would write that state back by itself (russ, 2026-11-17: "yes agreed to that rule.").
---

A dirty row must not start a sync before the writeback of the kernel.

<!-- background -->

**A dirty row never drives a sync point's sync before the kernel
would write that state back by itself.** A sync (`fsync`, a commit of the
filesystem, `syncfs`) makes the backing filesystem write what it holds, at
once. The rule was put to russ with
each kind of dirt named: "For a mutation that's the kernel's ordinary
writeback; for a lazytime timestamp it's the expiry". russ answered on
2026-11-17: "yes agreed to that rule."

Reading (b) is recorded in rows F1038 and F1062, and russ's answer above
agreed to it.

- **A mutation's row** waits for the kernel's ordinary writeback of dirty
  data (`vm.dirty_expire_centisecs`). When the backing writes its metadata
  is the backing's own: ext4's journal commits every 5 s by default
  (`JBD2_DEFAULT_MAX_COMMIT_AGE` in jbd2's header, Linux v6.8), sooner
  than the data, and that is not dcfs forcing it. The flusher looks once a
  `vm.dirty_writeback_centisecs`, so a row is old enough once it is older than
  `vm.dirty_expire_centisecs` and one such period (`WritebackSettings::Wait`,
  `OldEnough`; `formal/known_bugs/writeback_clock_young`), and the sync timer
  comes 10 s after that; with the period at
  0, the kernel's periodic writeback off, dcfs runs no periodic sync point
  (russ, 2026-12-18: "No periodic sync"), only one a due row drives, at
  most once an expiry. Row F1062 holds russ's words of 2026-11-15.
- **An access time on a `lazytime` mount** (an `atime` row; on any other mount
  the kernel writes it as it does the rest, and so does dcfs) waits for
  the dirtytime expiry (`dirtytime_expire_seconds`; at 0 every such row is
  due at once, as the kernel's next periodic flush then writes back every
  lazytime inode, `fs/fs-writeback.c:queue_io`, Linux v7.3-rc7), which
  `PeriodicSync::SyncDue` keeps
  ([sync points](/docs/rules/design/sync-points.md)).
- **A new kind of dirty row** must say when the kernel would write its
  state back, and drives no sync before then.

**A write through another proc mount raises no event on dcfs's watch.**
dcfs reads the three settings at its start and watches each file for
`IN_MODIFY` to notice a change (`WritebackWatch` in `dcfs/backing.h`),
which it reads before its next request. Every proc mount is a superblock
of its own (`fs/proc/root.c:proc_get_tree`, `get_tree_nodev`, Linux v6.18)
and makes its own inodes for `/proc/sys`
(`fs/proc/proc_sysctl.c:proc_sys_make_inode`), so a write through a second
proc mount, such as a container's `/proc`, changes the setting but raises
nothing on the watch (a bind mount of `/proc/sys` shares the inode and does
raise it). russ accepted this gap on 2026-12-11, and again on 2026-12-18
("Inotify anyway"): dcfs keeps the value it read last, and a missed
increase of the expiry makes it sync sooner than the kernel, which costs
spin-ups, not correctness (`formal/durability.tla`'s `NoEarlySyncfs`;
`limitations/durability_missed_change.cfg`). A dropped dentry would make a
new inode too; dcfs holds each file open, which keeps its dentry in use
(`fs/dcache.c:dentry_lru_isolate`). The facts are pinned by
`SysctlInotifyTest` in `test/qemu/guest/kernel_facts_test.cc`.

The rule does not cover a client's own `FSYNC` or `FSYNCDIR`, which the
caller asked for. The stop makes no sync, and neither does a start, except
the first one of a fresh cache (russ, 2026-12-22: "avoiding spinups during
shutdown"; [Sync points](/docs/rules/design/sync-points.md)): the rows a
clean stop leaves are carried to the next start on the same boot and
instance and drive its sync points under this rule, their age counted from
that start.

The rule is tested on a simulated clock that counts the syncs a
dirty row drives (`ClockTest.AMutationsRowDrivesNoSyncfsBeforeTheKernelsExpiry`
and `APeriodOfZeroRunsNoPeriodicSyncPoint` in
`dcfs/dir_cache_fs_times_test.cc`; row F1063), and modelled (`formal/durability.tla`'s `NoEarlySyncfs`, which
`known_bugs/durability_sync_before_expiry` violates).
