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
suspension point. When code holds the write lock, the code must not take an
order. A transaction must not contain a backing syscall. A call that crosses a
suspension point must return `co::Co`. A credential switch must not cross a
suspension point. When a mutation changes an inode after the start of a fill,
the fill must not record a fact about the inode.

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
2. **Shared state that changes is reachable only through its lock.** Each
   class of shared state has a mutex, and clang's annotations
   (`ABSL_GUARDED_BY`, `ABSL_EXCLUSIVE_LOCKS_REQUIRED`) refuse a use without
   it. State that no request holds over a pause has an `absl::Mutex`.
3. **Memory that must match the database has the database's lock.** `Cache` is
   the class of the connection that writes, the dirty state and the sets that
   decide what a record says (`open_for_write`, `written`, `open_files`,
   `unmarked_holds`, `dead_held`: `MayStoreUnseen`, `IsKept`). Its
   `co::Mutex`, which a coroutine may hold over a pause, is the *write lock*,
   and only a `WriteLock` takes it. A function that joins a write is a method
   that requires the lock.
   - The memory changes after the commit, before the lock is released. A
     change that claims something needs the token that only a commit gives:
     `co::Committed`, or `co::Synced` if it claims that something is on the
     disk. What only makes dcfs more careful needs none, so that a failure can
     be noted: a clock that advances, a flag that says there may be a row
     (`DirtyState::any`), a failure, or that a row is no longer known to be
     durable.
   - The fill guards have a mutex of their own. The start of a mutation moves
     them under the write lock, with no pause since its commit. A short step
     may move them without the write lock only if no fill of the inode can be
     past its check at that moment. The end of a mutation (`Mutation::End`, so
     its destructor can do it) is such a step: from the mutation's start,
     `FillGuards::inflight` makes every fill's check of the inode fail, and
     the end makes the check of every earlier `Version` fail. That a step does
     the latter is not enough. The end of a writable open is in no `inflight`:
     a fill can pass `CanFill`, pause, and then find the file no longer in
     `open_for_write`, and so record as known what it read before the last
     writes. So `EndWrites` and the removal from `open_for_write` are under
     one hold of the write lock.
   - The write lock comes first. Under any other mutex, nothing takes another
     one. The exception is the orders, which come before the write lock. (The
     lock of a sync point's steps, below, comes before those.) An *order* is a
     lock of coroutines whose only work is that two requests do not run in
     between each other. Who waits for it is suspended, and the thread goes on,
     so it may be held over SQL and over a call on a disk. It is never asked
     for under the write lock, nor by who holds it already. Who comes first
     gets it first. Three are a `co::Mutex`. Hidden names need one that stats
     can share, which ringwork does not have yet. There are four (none is built
     yet), taken in this sequence:
     1. *exec*, for each file: an exec, and what may write the file (row
        F4243).
     2. *error*, for each object: whoever asks the kernel for its write
        error, until its dirty row has the error (row F4257).
     3. *hidden names*, one for the mount: a change of hidden names on NFS.
        Stats share it (rows F4184 and F4258).
     4. *mark*, one for the cache: making the mark beside the database, and
        an open that cannot be recorded (row F4256).

     Hidden names come after exec and error because an open by handle stats
     the object, and so waits for that order. A sync point opens a file so
     while it has the file's error order. The last `RELEASE` of the file takes
     both, and would wait for the sync point for good if it had the hidden
     names first. A `RELEASE` or a `FORGET` may wait for an order. What the
     kernel needs in order to answer a call that a holder waits for may not.
     `formal/request_orders.tla` has this sequence. What an order is for has a
     model of its own, with the order's absence as a known bug
     (`sync_error_told`, `hidden_names_order`, `full_cache`), but for *exec*:
     `formal/reval_exec.tla` takes it as given that the requests of one file
     do not overlap. A fifth order is a change of this rule.
4. **What was read before a pause is recorded only through its `CacheFill`.** A
   `CacheFill` holds the `Version` at which it began: a value of the guards'
   counter (`FillGuards::seq`), which moves whenever a change of any inode
   starts or ends. A request takes the `Version` before it reads the cache, not
   only before it reads the disk. The functions that read the backing take the
   `CacheFill`, and recording is a method of `Cache` that takes it too, and
   checks it under the write lock. Whatever makes something known takes a
   `CacheFill` or a `Mutation`; what makes something unknown needs the write
   lock alone.
   - Taking a `Version` needs no write lock: an old one can only make the
     check refuse. The caller still gets its answer from what was read.
   - The counter is one for all inodes, not one for each. So a listing's one
     `CacheFill` also serves for children that it did not know when it began:
     the check asks for each child, as it is recorded, whether that child has
     changed since. A result of several reads has one `CacheFill`, from before
     the first.
   - A sync point (`BeginSync`) records nothing that it read, and keeps a
     plain `Version` and the dirty table's clock. A mutation's phase 3 is
     checked by `Mutation::Owns` instead, as its own start has moved the
     counter.
   - Every call that changes an object on the backing takes the `Mutation`
     that names the object, or for a create its directory.
5. **Every pause is visible.** A call that may pause returns `co::Co`. A
   transaction is one such call, and as a whole it is the visible pause. Its
   body is an ordinary function, which cannot `co_await`. But any SQL call in
   it may wait: ringwork runs SQLite on a stack of its own, and the thread
   goes on with other requests until SQLite has its answer. Only what the
   write lock guards is safe over a SQL call. So the body
   - holds no other mutex over a SQL call, such as the guards': another
     request on the thread could want it, and the thread would stop for good
     (an order of point 3 suspends who wants it, and may be held);
   - relies over a SQL call on no state that the write lock does not guard.
6. **The write lock is never held over a call on the backing disk**, as every
   other writer would wait with it, and never taken twice, which would wait
   for itself. Clang refuses the first: each backing call requires the absence
   of a capability, `may_wait_for_disk`, that a `WriteLock` takes, and a
   function that reaches the disk is passed on only as a `DiskRef`. Only what
   begins with no lock may say so, as a friend of `NoLockHeld`.
   `ProtocolEvents::BackingCall` refuses it when it runs. After the backing
   syscall of a mutation, nothing of the request can be cancelled.
7. **An answer from the cache is checked as a fill is.** Reads use other
   connections, each in one read transaction, and need no write lock. But a
   read shows the database as it was at its start, and the sets of point 3
   may have changed since. So they have a second clock, and a mark for each
   file whose sets are about to change: a write marks its files before its
   commit, and after it changes the sets and ends the mark in one step, which
   moves the clock. A request builds its whole answer, then asks in one step
   whether any of its files is marked or has moved since its `Version`. If so,
   it builds the answer once more under the write lock.

   A mark may end before the commit of a caller's transaction if its change
   only adds doubt (a file that is suspect or late from here on) and stays
   where the commit fails. An answer begun before the mark's end is refused if
   it is checked after the mark's start. One checked earlier is of the time
   before. One begun later finds the doubt there, whatever the rows say.

A write lock guards the cache, and not one thread that writes, as chosen on
2026-12-27 (russ, 2026-12-30: "Write lock", to "Use one write lock instead of
the writer thread you chose?"). A request writes by itself, with no switch of
threads when nobody else is writing.

Types do not refuse the use of a plain value that was copied out before a pause,
nor to record a value through a later `CacheFill` than the one that read it. A
review looks for both until a check does (rows F4158, F4159).

Nobody holds a mutex over a SQL call or a wait for a disk, but for the write
lock, which is held over SQL, the orders of point 3, which are held over both,
and the lock of a sync point's steps (`PeriodicSync::steps_`), which nobody
waits for: who finds it held goes on. What has another mutex in dcfs is a
library that can reach neither (`dcfs/mutex_users.txt`,
`//tools:mutex_users_test`). A library of another project that has one is on the
same list. It may reach a system call, so its reason there says that it makes
none that waits while it holds the mutex, and a review judges that. A review
also looks whether a library calls a function that it was given while it holds
the mutex.

**What dcfs does not follow yet.** Nothing in dcfs pauses today: it has one
thread, and `InlineIo` makes every call at once (`dcfs/inline_io.h`). So none
of these is a bug now, and each has to go before a request really waits (the
order is in the
[design](https://claude.ai/artifact/Fq5EhtM5tEsCDP7aMmiAXZ), under "Steps"):

- `Context` is passed by reference, and nothing guards what is in it. Only the
  start and the stop of a run take the `WriteLock` of its `Cache`
  (`dcfs/cache.h`); the requests still write through `Context::db`. Its mutex is
  an `absl::Mutex` so far, so the lint refuses a `co_await` under it
  (`bedrock-ends-at-pause`). The lint does not see a pause in a plain function,
  as SQLite on a stack of its own would make. There is no `CacheFill` (row
  F4162). A fill takes its `Version`, today a `FillSnapshot`, by hand
  (`BeginFill`), beside the values and not with them, so one taken too late
  compiles. `BeginMutation` reads `dirty.durable` before its transaction, and
  changes it and the guards after the commit, with nothing but the lack of a
  pause to hold them together.
- Some calls that make something known take neither a snapshot nor a
  `Mutation`, and some that change the disk take no `Mutation` (row F4160).
- Every `Request` has the one `Context::interrupts`, which knows a single
  current request, from its `Begin` to its `End`. Of two that overlap, one
  would ask about the interrupt of the other, or end it (row F4165).
- There is one connection, and nothing checks an answer from the cache as
  point 7 says.
- `formal/dcfs.tla` lets requests interleave at backing syscalls, and has each
  transaction as one step. With the check of point 7 that may stay; a small
  model of its own has to show it. What a request does after a read is then a
  step too, which the model lacks, as it does a cancel at every pause (row
  F4163).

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
