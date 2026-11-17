---
id: rule-dirty-row-no-sooner
kind: local
mechanized: none
audience: [author, protocol, correctness]
strength: rule
section: sync-points
order: 20
layout: block
title: A dirty row forces no write sooner than the kernel would
index: protocol
index_order: 145
index_text: A dirty row never makes dcfs force a write sooner than the kernel would do it itself (russ, 2026-11-17).
---

**A dirty row never makes dcfs force a write sooner than the kernel would
do it itself.** The rule was put to russ with each kind of dirt named: "For
a mutation that's the kernel's ordinary writeback; for a lazytime timestamp
it's the expiry". russ answered on 2026-11-17: "yes agreed to that rule."
A sync point's `syncfs` makes the backing filesystem write what it holds,
at once. So for each kind of dirty row, the sync it drives waits until the
kernel would write that state back by itself:

- **A mutation's row** waits for the kernel's ordinary writeback of dirty
  data and metadata (`vm.dirty_expire_centisecs`). russ, 2026-11-15:
  "writing back dirty data every so often is part of its durability
  promise". Today's `--sync_interval_sec` (5 s by default) runs sooner, and
  breaks this rule. Plan step 26.39, amended by 26.48, removes the flag and
  takes the period and the horizon from `vm.dirty_writeback_centisecs` and
  `vm.dirty_expire_centisecs`. russ, 2026-11-15: "I agree to removing
  sync_interval_sec. Make sure to set an inotify watch on
  vm.dirty_writeback_centisecs and vm.dirty_expire_centisecs and update
  the internal timer accordingly when it changes."
- **An access time on a `lazytime` mount** (an `atime_only` row) waits for
  the dirtytime expiry (`dirtytime_expire_seconds`), which
  `DirCacheFS::SyncDue` keeps today ([Sync points](#sync-points)).
- **A new kind of dirty row** says when the kernel would write its state
  back, and waits that long before it may drive a `syncfs`.

Two syncs are not a dirty row forcing a write, and the rule does not cover
them. A client's own `FSYNC` or `FSYNCDIR` is one: the caller asked for it.
The clean shutdown's sync is the other: it keeps dcfs's shutdown promise.
