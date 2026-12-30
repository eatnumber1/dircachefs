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

A request must hold the state of the request. `Context` must not hold the state
of a request. Code must not change shared state without the lock of the shared
state. Code must not change the cache database without the write lock. Code
must not change the dirty state without the write lock. A mutation must not
start without the write lock. A transaction of the write lock may cross a
suspension point. A transaction must not contain a backing syscall. A call that
crosses a suspension point must return `co::Co`. A credential switch must not
cross a suspension point. When a mutation changes an inode after the start of a
fill, the fill must not record a fact about the inode.

<!-- background -->

The planned architecture (not built) runs requests as C++ coroutines
over io_uring, with several requests in flight on one thread and several
threads. A request can pause at any `co_await`, and others run meanwhile: at
every backing syscall, and at every SQLite call once SQLite's I/O is on the
ring. No code may depend on its author remembering what the others could
change. The design for that (russ, 2026-12-30: "Yes write down the design
rule here"):

1. **State of one request belongs to that request.** Its outermost coroutine
   owns a `Request` and passes it down. `Context` never holds anything that
   means "the request that runs now".
2. **Shared state that changes is reachable only through its lock.** A
   visitor gives access to it. A step that cannot pause uses `With`, whose
   body is an ordinary function. A step that may pause uses a `co::Mutex`,
   which a coroutine may hold over a wait.
3. **Memory that must match the database has the database's lock.** There is
   one connection that writes, and one *write lock* for it, the dirty state
   (`Context::dirty`) and the fill guards (`Context::fills`). They are
   reachable only through a `CacheWriter`, which only `Write` gives. The body
   of a `Write` commits, then changes the memory, and only then is the lock
   released. A body that fails before its commit changes no memory, but for
   what is safe without the row: a clock that has advanced, or a flag that
   says there may be a row (`DirtyState::any`).
   - The sets that decide what a record says are such memory too:
     `open_for_write`, `written`, `open_files`, `unmarked_holds`,
     `dead_held` (`MayStoreUnseen`, `IsKept`).
   - A short step without a pause may change the guards outside `Write` only
     if no fill of the inode can be past its check at that moment. The end of
     a mutation (`Mutation::End`, so its destructor can do it) is such a step:
     from the mutation's start, which is inside `Write`,
     `FillGuards::inflight` makes every fill's check of the inode fail, and
     the end makes the check of every earlier `Version` fail. That a step does
     the latter is not enough. The end of a writable open is in no `inflight`:
     a fill can pass `CanFill`, pause, and then find the file no longer in
     `open_for_write`, and so record as known what it read before the last
     writes. So `EndWrites` and the removal from `open_for_write` are in one
     `Write`. With several threads, the end of a mutation and the taking of a
     `Version` need a short lock of the guards' own.
4. **A result read before a pause is recorded only as a `Versioned<T>`**: the
   value, with the `Version` from before it was read. A `Version` is a value of
   the guards' counter (`FillGuards::seq`), which moves whenever a change of
   any inode starts or ends. The function that reads the backing takes the
   `Version` itself, before its first backing call, and returns the
   `Versioned<T>`, so no author can take it too late. Recording accepts
   nothing else, and checks the `Version` against the guards inside its
   `Write`.
   - Taking a `Version` needs no lock: an old one can only make the check
     refuse. The caller still gets its answer from what was read.
   - The counter is one for all inodes, not one for each. So a listing's one
     `Version`, taken before its first call, also serves for children that it
     did not know when it began: the check asks for each child, as it is
     recorded, whether that child has changed since. A result of several
     reads has the `Version` from before the first.
   - A sync point (`BeginSync`) has no value, only a `Version` and the dirty
     table's clock. A mutation's phase 3 is checked by `Mutation::Owns`
     instead, as its own start has moved the counter.
5. **Every pause is visible.** A call that may pause returns `co::Co`, SQL
   included.
6. **`Write` never waits on the backing disk**, as every other writer would
   wait with it, and never contains another `Write`, which would wait for
   itself. Code that joins a transaction takes a `CacheWriter &`. A request
   can be cancelled while it waits for the lock; once it has the lock, the
   body runs to its end.

Reads use other connections, each in one read transaction, and need no write
lock.

Types do not refuse the use of a plain value that was copied out before a
pause. A review looks for that, and a value that could corrupt the cache once
it is old is returned as a `Versioned<T>`.

**What dcfs does not follow yet.** Nothing in dcfs pauses today: it has one
thread, and `InlineIo` makes every call at once (`dcfs/inline_io.h`). So none
of these is a bug now, and each has to go before a request really waits:

- `Context::request` is the state of the request that runs now.
  `KeepsRequestState` puts it back after a wait.
- `Context` is passed by reference, and nothing guards what is in it. There is
  no `Write`, `CacheWriter`, `Request` or `Versioned<T>`. A fill takes its
  `Version`, today a `FillSnapshot`, by hand (`BeginFill`), beside the values
  and not with them, so one taken too late compiles. `BeginMutation` reads
  `dirty.durable` before its transaction, and changes it and the guards after
  the commit, with nothing but the lack of a pause to hold them together.
- There is one connection, and every transaction is an ordinary function
  (`sqlite3::Connection::Transaction`). In ringwork, `co::SqliteConnection`
  can wait, but its `Run` hides where.
- What a read compares with memory (`IsHeldUnmarked`, say) is not decided: a
  read transaction shows the database as it was at its start, and the memory
  may have changed since.
- `formal/dcfs.tla` lets requests interleave at backing syscalls, and has each
  transaction as one step. For writers that stays right, as the write lock
  covers the transaction and its memory. A read that pauses inside its
  transaction, or a pause between a read and its use, is not in the model.

What the code follows already:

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
- **No transaction contains a backing syscall**: backing I/O first, then one
  short transaction (`ProtocolEvents::BackingCall`).
- **A check and what it vouches for have no suspension point between
  them**, or are in one transaction. A directory listing is taken from the
  cache right after the completeness check (`DirCacheFS::ListCached`), and
  everything that needs a syscall comes after.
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
