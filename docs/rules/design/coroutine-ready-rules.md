---
id: rule-coroutine-ready-rules
kind: local
mechanized: none
audience: [author, protocol, correctness]
strength: rule
section: coroutine-ready-rules
order: 10
layout: block
title: Rules that hold now so that coroutines need no redesign
index: protocol
index_order: 70
index_text: Rules that hold now so that coroutines need no redesign.
---

The planned architecture (not built) runs requests as C++ coroutines
over io_uring, with several requests in flight on one thread and several
threads. Every backing syscall becomes a suspension point, and so might
every SQLite call if SQLite's I/O moves onto the ring through a custom
VFS. The code already follows the rules that make that safe:

- **One SQLite connection per thread (per ring), shared by its
  coroutines.** Transactions never span a suspension point: backing I/O
  first, then one short synchronous transaction. Connection pooling is only
  needed if transactions must span awaits, which write-through never
  requires.
- **Fill guards** (`cache::BeginFill`, `CanFill`, `Mutation`;
  `FillGuards` in `dcfs/context.h`). A *fill* reads the backing filesystem
  and then records what it read as present: an attribute refresh, an xattr
  refresh, a directory population. Without a guard, a fill that read before
  a mutation's syscall landed could commit after the mutation's phase 3,
  overwriting the fresh state with stale state forever. The guard:
  - a logical clock `seq`, advanced by every mutation's phase 1 and end;
  - `inflight[id]`: how many mutations of the inode are between phase 1
    and their end;
  - `touched[id]`: `seq` at the latest phase 1 or end of a mutation of the
    inode (pruned past `max_touched` entries, 65536 by default, by raising
    a `floor` below which every snapshot is invalid; also the end of a
    file's writable open, `cache::EndWrites`);
  - a fill takes a snapshot of `seq` before its first syscall, and may
    record something about inode `id` only if, at commit time and in the
    commit's transaction, no mutation of `id` is in flight and none began
    or ended since the snapshot. Otherwise it records nothing and answers
    its own caller from what it read.

  The guard lives in memory, not in the database: it protects only
  in-process concurrency (a crash makes everything a mutation touched
  unknown through the dirty set anyway), and a fill must be able to check
  rows it did not know about when it started (a population's children).
- **Compare-and-set completeness.** A directory listing is recorded as
  complete only if no mutation of the directory interfered (the fill guard)
  and its `epoch` did not move while it was reading (something else, such
  as an invalidation or an out-of-band reconciliation, cleared its
  completeness meanwhile).
- **Mutations own their phase-3 writes** only while no overlapping
  mutation of the same inode exists (`Mutation::Owns`).
- **A sync point clears only what its `syncfs` covers**: rows in its
  snapshot of the dirty set whose inode no mutation touched since (see
  [Sync points](#sync-points)).
- **A check and what it vouches for have no suspension point between
  them.** A directory listing is taken from the cache right after the
  completeness check (`DirCacheFS::ListCached`), and everything that needs
  a syscall comes after.
- **A mutation verifies in phase 1 what it resolved before it.** `Rename`
  resolves its source and destination (which may take syscalls) and phase
  3 links the names to those ids, but `Mutation::Owns` only notices
  overlaps from phase 1 on. So `Rename` takes a fill snapshot before
  resolving, and `cache::BeginRename` checks, in phase 1's transaction,
  that no mutation of the parents, the source or the destination began or
  ended since or is in flight; if one did, it writes nothing and `Rename`
  resolves again (a few times, then `EAGAIN`). `RemoveChild` (unlink,
  rmdir) does the same for the parent and the child it resolved
  (`cache::BeginRemove`): its `unlinkat` removes whatever the name holds
  when it runs, while phase 1 marks the resolved child's attributes
  unknown and phase 3 settles that child's row. Without the check, a
  rename onto the name between the resolve and phase 1 would make the
  unlink remove a different object, whose link count would stay cached as
  current, and settle the wrong row.
- **Credential switches never span a suspension point.** `AsCaller` wraps
  exactly one synchronous syscall, and the switch is per thread (see
  [Caller credentials](#caller-credentials)).
- **Replies can be deferred.** A `FuseRequest` is neither copied nor moved;
  it owns exactly one reply, and libfuse allows replying from any thread.

Places still marked `TODO(coroutines)`: `ListCached` populates an
incomplete directory once and replies `EAGAIN` when a concurrent request
kept that population from being recorded (nothing can today), where it
must instead wait until no mutation of the directory is in flight and
populate again, the wait an interruption point (`getdents(2)` has no
`EAGAIN`; `formal/`, `ReaddirNeverRefused`, F818). From that wait until
it has recorded its listing or replied, the listing holds new mutations
of the directory back (foreman Brooks's ruling, option (a)): each waits,
also an interruption point, until that one listing has recorded, while
those already in flight end (`formal/`, `M_blocked`, `MutationReplies`).
So a mutation of the directory may wait for a listing's population, a
latency the backing directory would not impose; without the hold, a
mutation starting during each population starves the listing
(`formal/limitations/readdir_retry_defeated`). Option (b), a ticket per
waiting listing that every mutation arriving later waits for, was not
chosen: the ruling took it for the same guarantee with more state. The
model finds that (a) does not give that guarantee yet: a mutation
waiting for another listing, released by that listing's record, can
still start during the first one's population, so with a stream of
listings and mutations that listing waits again, and from four requests
a mutation waiting for it too
(`formal/limitations/listing_hold_defeated`, `blocker_hold_defeated`;
F818, open). Also marked,
`Rename` and `RemoveChild` retry their resolve when phase 1 finds it
stale, where a coroutine would wait for the mutation instead. The
retries are not real retries yet: when the resolve is a cache hit,
nothing suspends between the attempts, so an overlapping mutation still in
flight makes every attempt fail at once (`EAGAIN`, which `rename(2)` and
`unlink(2)` callers do not expect). The coroutine design needs "wait until
the overlapping mutation ends" in all three places. The
status macros embed `return` and will need `co_return` variants.
