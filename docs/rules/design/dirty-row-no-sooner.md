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
index_text: A dirty row never drives a sync point's syncfs before the kernel would write that state back by itself (russ, 2026-11-17: "yes agreed to that rule.").
---

**A dirty row never drives a sync point's `syncfs` before the kernel
would write that state back by itself.** A `syncfs` makes the backing
filesystem write what it holds, at once. The rule was put to russ with
each kind of dirt named: "For a mutation that's the kernel's ordinary
writeback; for a lazytime timestamp it's the expiry". russ answered on
2026-11-17: "yes agreed to that rule."

(Brooks's reading (b), messages 573 and 579, which russ's answer above
agreed to; the items' wording is Church's:)
- **A mutation's row** waits for the kernel's ordinary writeback of dirty
  data (`vm.dirty_expire_centisecs`). When the backing writes its metadata
  is the backing's own: ext4's journal commits every 5 s by default
  (`JBD2_DEFAULT_MAX_COMMIT_AGE` in jbd2's header, Linux v6.8),
  sooner than the data, and that is not dcfs forcing it. Today's
  `--sync_interval_sec` (5 s by default) drives a `syncfs` sooner, and
  breaks this rule; plan step 26.39 keeps the flag. Removing it, and
  taking the period and the horizon from the kernel's settings, is row
  F1062, which holds russ's words of 2026-11-15.
- **An access time on a `lazytime` mount** (an `atime_only` row) waits for
  the dirtytime expiry (`dirtytime_expire_seconds`), which
  `DirCacheFS::SyncDue` keeps today ([Sync points](#sync-points)).
- **A new kind of dirty row** must say when the kernel would write its
  state back, and drives no `syncfs` before then.

Two syncs are not a dirty row driving a write, and the rule does not cover
them. A client's own `FSYNC` or `FSYNCDIR` is one: the caller asked for it.
The clean shutdown's sync is the other: dcfs promises that after a clean
shutdown the backing holds every mutation it acknowledged and the cache
records `clean_shutdown`, so the next start needs no recovery
(`backing::FinishRun`).

No check enforces the rule yet: row F1063 asks for a guest test on a
simulated clock that counts the `syncfs` calls a dirty row drives.
