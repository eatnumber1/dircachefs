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

Each thread must have an SQLite connection of the thread. A transaction must
not cross a suspension point. A credential switch must not cross a suspension
point. When a mutation changes an inode after the start of a fill, the fill
must not record a fact about the inode.

<!-- background -->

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
- **Fill guards** (`BeginFill`, `CanFill`, `Mutation`;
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
    file's writable open, `EndWrites`);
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
- **A sync point clears only what its sync covers**: the row of an object whose
  sync began after its last change, with no mutation of it since or under way
  (see
  [Sync points](#sync-points)).
- **A check and what it vouches for have no suspension point between
  them.** A directory listing is taken from the cache right after the
  completeness check (`DirCacheFS::ListCached`), and everything that needs
  a syscall comes after.
- **A mutation's resolve holds until its syscall.** `Rename` and
  `RemoveChild` (unlink, rmdir) resolve their names (which may take
  syscalls) before phase 1, and phase 3 settles the rows of the ids they
  resolved, while `Mutation::Owns` only notices overlaps from phase 1 on.
  What a name holds changes only with a change of its parent's entries,
  and the kernel holds each parent's lock from before it sends the request
  until the reply (`fs/namei.c`: `__start_renaming`'s `lock_rename`,
  `filename_unlinkat`'s and `filename_rmdir`'s `start_dirop`; Linux
  v7.3-rc7), so the syscall acts on the ids resolved, with coroutines too.
  Phase 1 refuses nothing (the invariant checker's no-phase-1-refusal;
  `formal/known_bugs/rename_stale_source.tla` is what a change of the
  entries in between would do). Until step 24.11 `Rename` and
  `RemoveChild` checked their resolve in phase 1 and resolved again.
- **Credential switches never span a suspension point.** `AsCaller` wraps
  exactly one synchronous syscall, and the switch is per thread (see
  [Caller credentials](#caller-credentials)).
- **Replies can be deferred.** A `FuseRequest` is neither copied nor moved;
  it owns exactly one reply, and libfuse allows replying from any thread.

Places still marked `TODO(coroutines)`: `ListCached` populates an
incomplete directory once and replies `EAGAIN` when a concurrent request
kept that population from being recorded (nothing can today), and a
boundary whose stub a listing or probe could not record is `EAGAIN` the
same way (`WithStub`, `dcfs/backing.cc`); a coroutine would wait for the
mutation instead. The status macros embed `return` and will need
`co_return` variants.
