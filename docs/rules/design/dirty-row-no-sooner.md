---
id: rule-dirty-row-no-sooner
kind: local
mechanized: none
audience: [author, protocol, correctness]
strength: rule
section: sync-points
order: 20
layout: block
title: A dirty row drives no syncfs before the kernel's own writeback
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

Reading (b) is Brooks's, recorded in rows F1038 and F1062, and russ's
answer above agreed to it. Church wrote the wording of the items below.

- **A mutation's row** waits for the kernel's ordinary writeback of dirty
  data (`vm.dirty_expire_centisecs`). When the backing writes its metadata
  is the backing's own: ext4's journal commits every 5 s by default
  (`JBD2_DEFAULT_MAX_COMMIT_AGE` in jbd2's header, Linux v6.8), sooner
  than the data, and that is not dcfs forcing it. Today's
  `--sync_interval_sec` (5 s by default, `dcfs/main.cc:sync_interval_sec`)
  drives a `syncfs` sooner, and breaks this rule; plan step 26.39 keeps
  the flag. Removing it, and taking the period and the horizon from the
  kernel's settings, is row F1062, which holds russ's words of
  2026-11-15.
- **An access time on a `lazytime` mount** (an `atime_only` row) waits for
  the dirtytime expiry (`dirtytime_expire_seconds`), which
  `DirCacheFS::SyncDue` keeps today
  ([sync points](/docs/rules/design/sync-points.md)).
- **A new kind of dirty row** must say when the kernel would write its
  state back, and drives no `syncfs` before then.

The rule does not cover two syncs: a client's own `FSYNC` or `FSYNCDIR`,
which the caller asked for, and the clean shutdown's sync, which keeps
dcfs's shutdown promise: after a clean shutdown the backing holds every
mutation it acknowledged and the cache records `clean_shutdown`, so the next
start needs no recovery (`backing::FinishRun`).

No check enforces the rule yet, because no test of it can pass today: the
fixed 5 s period breaks it for a mutation's row until row F1062 lands.
Row F1063 asks for a test of the rule: a simulated clock that counts the
`syncfs` calls a dirty row drives. It lands with or after F1062.
