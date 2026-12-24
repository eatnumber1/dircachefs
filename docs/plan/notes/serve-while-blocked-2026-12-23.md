# Serving while a backing call is blocked

**Deferred: a design to keep in mind, not to build yet.** russ, 2026-12-23,
asked whether step 1 may come before the deployment: "No. Multithreading is a
huge project and we should not even start on it yet."; and then: "You can
think about how multithreading will work, and you can keep it in mind when
designing... but don't build anything." Rows F1552, F3067.

Written by: Opus 5.6 (2026-12-23), a worker for Product. For russ to read
before any code. Rows F1552, F818, F4011. Read at main `f0a7a1d86`, and Linux
v6.12, v6.18 and v7.3-rc7. Nothing was built or measured.

**[I]** marks what I inferred. The rest was read in the code, the models or the
kernel's source; the appendix says where.

## The problem

dcfs has one thread and finishes one request before it takes the next. While a
disk spins up or an NFS server is away, a program that lists a directory dcfs
has fully cached waits too. With NFS that will be common.

## The recommendation

**Let only cached answers overtake.** A second thread waits beside the first.
While the first is stuck in a backing call, the second takes new requests and
answers those the cache alone can answer. It parks the others, untouched, for
the first thread to serve in order later. One lock covers all of dcfs's state,
and the first thread lets go of it only for the backing call itself.

- Browsing a cached tree goes on during a spin-up.
- A cold listing pays a lock and an unlock per backing call, and no switch
  between threads **[I]**.
- At most one request that needs the backing is ever in progress, as today. So
  no two changes, no two listings and no two opens can meet.
- The safety is mostly there already. Before a change reaches the backing, dcfs
  marks everything it may touch as unknown. A request about such a thing cannot
  be answered from the cache, so it is parked.
- Nothing has to be undone later. More threads under the same lock is the next
  step, and coroutines would need the same parking, the same tests and the same
  cleaning of shared state.

What it does not fix: a request that needs the backing still waits, even if its
own file is in memory. That includes every `open`, `statfs`, and the attributes
of a file that is open at that moment.

## The options

| | (a) cached answers overtake | (b) coroutines, one thread | (c) several serving threads |
|---|---|---|---|
| Gives | cached reads never wait for the backing | any number of requests in progress | the same, and more than one CPU |
| Code | the loop, about 90 call sites that release the lock, a few shared fields | every function from the handlers to a backing call changes its type | locks throughout, and a database connection per thread |
| New overlaps | cached reads inside one other request | all of them | all of them, also between two lines of code |
| Model | one small new model | four of the models must learn to overlap | the same, and data races, which TLA+ does not see |
| Later | is step 1 of the others | needs its own helper threads all the same | one writer at a time in SQLite, whatever we do |

Two facts weigh against starting with (b):

- **io_uring does not make these calls asynchronous.** The kernel runs `statx`,
  `unlinkat`, `renameat2`, `mkdirat` and `fsync` in threads of its own.
  `open_by_handle_at`, `name_to_handle_at`, `getdents64` and most of our
  `ioctl`s have no io_uring operation in any of the three kernels. Nearly every
  request needs one of them. So helper threads are needed either way.
- **io_uring cannot carry the caller's umask.** Its threads share the
  process's, so a create would need our own thread to be right **[I]**.

A middle way, (b2), gives what (b) gives for blocked calls and keeps the code
as it is: **a thread for each request in progress, still one lock**. Only one
thread runs dcfs's code at a time; the lock is let go only in a backing call.
Those are exactly the points where the model already lets requests meet. It is
what I would build second.

## What holds in each case

- **A change, then a read of the same thing.** The read is parked until the
  change is recorded. The kernel also holds the directory's lock until our
  reply, so a second change of the same names, or a listing of that directory
  through a program, does not even arrive.
- **Order.** Only requests that have no answer yet are overtaken, and programs
  may not rely on an order between those. Parked ones keep theirs.
- **Forgets and releases** are parked. They have no waiting caller.
  A late forget is harmless: the kernel's counts only add up.
- **Killing a program.** Once dcfs has read a request, only our reply lets its
  caller die, even from `kill -9`. Today a request we have not read can be
  withdrawn. So parking must not make things worse: a parked request whose
  caller is killed is answered at once, since nothing was done for it.
- **The request that is stuck** still cannot be killed in step 1. For a read,
  dcfs can answer the caller at once and let the call finish on its own; that
  is a small step 3. For a change it cannot: the kernel would let go of the
  directory while the change may still happen.
- **A stop.** dcfs must wait for the stuck call, as today. Parked requests are
  dropped, as unread ones are today. On NFS a `kill -9` of dcfs mostly ends the
  wait; on a disk nothing does. Either way the next start recovers.

## Listings, and your ruling of 2026-11-18

Two whole requests in progress (step 2) bring back the question of a listing
beside a change. You decided it: "I agree to the no-hold listing design.
However when we do coroutines I want to reopen the topic of a FIFO queue for
serializing mutations. We don't need to open that now, but I don't like the
FIFO queue idea." The design is that a listing never waits for a change and
never holds one back; it records name by name, and leaves out a name that a
change touched meanwhile. It is on branch `step-F818`, with its model, and was
never landed. Row F818 has the decision since 2026-12-23; before, it told the
older plan.

- **Step 1 does not touch it.** One listing or one change at a time. The
  parked requests do wait in order of arrival, changes among them. That is the
  queue the kernel keeps for us today, not a new rule for changes; it goes
  when step 2 comes.
- **Step 2 must land it first**, and is when the FIFO topic reopens.

The appendix says what of the branch still holds.

## The order of work

1. Row F4011: the build that finds data races (your precondition of
   2026-12-20).
2. The model `overtake.tla`, then the tests, then step 1.
3. The merge of listings, brought up to date; then step 2, several requests in
   progress (b2).
4. Step 3: a killed reader is answered while its call goes on.

**The model first.** One request that stops at each backing call, cached
requests beside it, parking, forgets, interrupts and a stop. It must show:
every request is answered once; a parked one has changed nothing; a cached
answer was true at some moment while its caller waited; parked requests are
served once the call returns, however many cached ones keep coming; a stop
leaves nothing half done.

**The tests wait for an event, never for time.** In unit tests the fake
backing call blocks until the test lets it go, and the test does so only
after it has read the cached reply. In a guest the backing is frozen
(`FIFREEZE`) under a `mkdir`, or its device suspended under a read, and thawed
only after a cached listing came back. On today's code that reply never comes,
so the test ends as a hang. For NFS: the server stopped, then started.
`fault_freeze.sh` says today that the cached read waits; that part moves to the
new test.

## With the sync points and the timer

- The `fsync` step is to do one object at a time and serve requests in
  between. Build it as work the loop holds: one `fsync`, then one request, then
  the next `fsync`. Not as a loop inside the request that found the sync due.
  Then step 1 adds, with no further work, that cached answers are also served
  *during* each `fsync`.
- Between two `fsync`s a file may be closed or removed. The point must hold its
  own descriptor for the file it syncs, not a pointer to the table's.
- The timer is one more thing the first thread waits for. If it fires while a
  request is stuck, it is seen when that request ends. No sync then runs inside
  a change. With step 2 it can, and "arm at the change's end" (timer design,
  item 5) becomes necessary.

## Questions for you

1. **May this start before the first deployment?** On 2026-12-16 you put
   serving several requests off until after it. Recommendation: yes, for step 1
   only, after the `fsync` step and the timer. NFS is not pleasant without it,
   and it is far smaller than what you put off.
2. **For step 2, threads under one lock instead of C++ coroutines?** The plan
   says coroutines over io_uring (2026-10-17). Recommendation: threads. They
   give the same overlaps, the code and the caller's credentials stay as they
   are, and io_uring would not remove the threads. FUSE over io_uring as the
   transport remains possible. Decide it when step 1 is done.
3. **Should a signal the program handles end a request?** The October
   decision (phase 22) names "Ctrl+C, a signal, a timeout". Today any signal
   does it,
   so `stat` can fail with `EINTR` in a program with a timer signal, or after a
   Ctrl+Z and `fg`. ext4, xfs, btrfs and NFS do not do that **[I]**. Waiting
   longer in dcfs's queue would make it more common. Recommendation: only a
   signal that ends the program, which covers Ctrl+C and `timeout`.

---

## Appendix A: what relies on one request at a time

"Step 1" says whether cached requests inside another's backing call can
break it; "step 2", whether two whole requests can.

### Holds already

| What | Where |
|---|---|
| No transaction and no open statement at a backing call | checked at each by `dcfs/testonly/invariant_checker.h`, "no-transaction-at-backing-call" |
| A fill records nothing a change touched meanwhile | `dcfs/metadata_cache.h:CanFill`, `BeginFill`; `dcfs/context.h:FillGuards` |
| A listing is complete only if the directory's `epoch` stood still | `dcfs/backing.cc:PopulateDirectory` |
| A change records only what it alone owns | `dcfs/metadata_cache.h:Mutation`, `Owns` |
| A sync point keeps the rows touched since it began | `dcfs/metadata_cache.cc:BeginSync`, `ClearDirty` |
| A listing is taken with no call between the check and the read | `dcfs/dir_cache_fs.cc:ListCached` |
| Credentials are switched around one call, per thread | `dcfs/backing.cc:AsCaller`, `SwitchTo`, `RestoreRoot` |
| Requests read and not answered have a table; a nested message restores the outer one's `unique` | `dcfs/session_loop.cc:ServeMessage`, `unanswered_` |
| Requests run inside another's backing call in tests today | the hooks of `dcfs/dir_cache_fs_test.cc` (its head comment), checked against the models by `//dcfs:dir_cache_fs_trace_test` |

### Must change for step 1

| What | Where |
|---|---|
| Nothing can refuse a backing call. `BackingCall` returns nothing. For a cached request it must say "not from the cache", with no reply sent, so that the request can be parked whole | `dcfs/backing.cc:BackingCall`, `dcfs/dir_cache_fs.h:BackingCall` (60 and 30 call sites) |
| `FuseRequest` owns exactly one reply. A parked request needs a way to give it back | `dcfs/fuse_request.h:FuseRequest` |
| The sync point runs at the head of every request, a cached one too | `dcfs/fuse_dispatch.cc:GetFS`, `dcfs/dir_cache_fs.cc:MaybeSyncNow` |
| Work at each request's end would run inside another: the settle of rows given back, the holds, the durable point | `dcfs/dir_cache_fs.cc:SettleReinstated`, `ReconcileUnmarked`, `FinishSyncPoint` (`durable_point_due_`) |
| One request's scratch kept in a shared member | `remaking_placeholder_`, `remade_placeholder_` (`dcfs/dir_cache_fs.cc:Lookup`, `PlaceholderAttr`) |
| Counters read as a difference around one request | `dcfs/context.h:Context` (`backing_calls`, `first_backing_call`), read in `dcfs/fuse_dispatch.cc:LogRequest` |
| Two buffers, one for the request, one for the drain | `dcfs/session_loop.cc:Drain`, `ReadToDrain` |
| At most one request read ahead; it is served without a look at its interrupt | the same, and `Run` |
| The signal mask is right for one thread | `dcfs/session_loop.cc:Run`. The rule is known: block every signal around the thread's start (row F1552) |
| The umask belongs to the process | `dcfs/backing.cc`, the comment above `SavedGroups`. The second thread needs `unshare(CLONE_FS)`, or SQLite could make a file under a caller's umask |

The requests a cached answer exists for: `LOOKUP`, `GETATTR`, `OPENDIR`,
`READDIR`, `READDIRPLUS`, `READLINK`, `GETXATTR`, `LISTXATTR`, `RELEASEDIR`,
`FLUSH`. A `READDIRPLUS` that finds one entry it cannot answer may reply the
ones before it: the same short listing as for an interrupt
(`dcfs/dir_cache_fs.cc:ShortListingOnInterrupt`).

They write little: an access time in the cache (`StampAtime`, a compare and
set) and the lookup count (`ReplyEntry`). Neither moves an entry of
`backing_files_`, `open_files_`, `removed_` or `written_`, into which the
stuck request may hold references. That is why step 1 is small **[I]**.

A bound is needed on the bytes of parked requests. Past it dcfs reads no more,
and cached answers wait too: slower, not wrong.

### Must change for step 2

| What | Where |
|---|---|
| References into tables held across a call; another request may erase or move the entry | `dcfs/dir_cache_fs.cc`: `RefreshAttrsOf`, `UnseenFdOf` and `FreshAttr`, `Fsync`, `OpenInode` (`backing_it`), `Release` (`backing_file`), `IoFd` and its callers, `Readlink`, `Getxattr` and `Fsyncdir` on a removed object, `PinnedRootStat`, `SweepPins` |
| Two opens of one file both register a backing file; the kernel refuses the second | `OpenInode`: looks in `backing_files_`, calls, then inserts |
| A last forget reads the file's attributes after it left `written_`; a new lookup and open may come between | `ReconcileWritten` |
| A failed writer's open beside a reader's hold | row F3019 |
| Whether the kernel holds a nodeid is asked before the unlink | `HoldForRemoval`; safe for a last name, since its attributes are unknown by then **[I]** |
| The dead connections' end: the guard's step cannot be tested today | `CheckDeadConnections` |
| Listings that could not be recorded answer `EAGAIN` | `dcfs/backing.cc:ListUntilComplete`, `WithStub`: Appendix D |
| Kernel attributes dropped after a change: the order is assumed, not checked | `formal/README.md`, "Where the drop goes" |

One database connection stays enough for (a), (b) and (b2): it is used by one
thread at a time, under the lock. SQLite allows that in the mode dcfs opens it
in (`SQLITE_OPEN_NOMUTEX`) **[I]**: check it against the pinned build. With
(c) each thread needs one, and two writers meet `SQLITE_BUSY`.

**The variant of (a) not taken.** The main thread could keep all state and hand
each call to a helper thread. No lock then, but two thread switches for every
backing call, and a cold listing makes several for each file. Neither cost is
measured; measure the cold listing before and after step 1.

## Appendix B: the kernel

| Fact | Source |
|---|---|
| A caller killed after dcfs read its request waits for the reply. One not yet read is taken back | `fs/fuse/dev.c:request_wait_answer`, v6.12 and v7.3-rc7 |
| Any signal queues an interrupt, not only a deadly one | the same; `SIGSTOP` in `test/qemu/guest/kernel_facts_fuse_interrupt_test.cc` |
| A signal that ends the program puts `SIGKILL` in every thread's own pending set | `kernel/signal.c:complete_signal`, v6.18; so `SigPnd` of the caller's `/proc` status should show it **[I]**; needs its test |
| Interrupts come before forgets, those among requests | `fs/fuse/dev.c:fuse_dev_do_read` |
| `openat`, `openat2`, `statx`, `unlinkat`, `renameat`, `mkdirat`, `symlinkat`, `linkat`, `fsync`, `sync_file_range`, `fallocate`, `ftruncate` and the four xattr reads and sets exist in io_uring in all three kernels | `include/uapi/linux/io_uring.h` |
| None exists for `open_by_handle_at`, `name_to_handle_at`, `getdents64`, `mknodat`, `readlinkat`, `syncfs`, `statfs`, `listxattr`, `removexattr`, `fchmodat`, `fchownat`, `utimensat`, `copy_file_range` | the same |
| `IORING_OP_URING_CMD` is no general `ioctl`: of the filesystems only btrfs has it (v6.18 on), and FUSE for its own transport | `git grep uring_cmd -- fs` |
| `statx`, the name changes, xattrs and `fsync` are always run by a kernel thread | `REQ_F_FORCE_ASYNC` in `io_uring/statx.c`, `fs.c`, `xattr.c`, `sync.c` |
| Those threads share the process's umask | `kernel/fork.c:create_io_thread` (`CLONE_FS`); `fs/namei.c` strips by the running thread's |
| Other credentials need a registration for each caller | `io_uring/io_uring.c`, `personality` |
| Cancelling a running operation wakes only an interruptible sleep | `include/linux/sched/signal.h:__set_notify_signal`, `signal_pending_state` |
| NFS waits mostly end on `SIGKILL` alone, some on nothing | `net/sunrpc/sched.c:rpc_wait_bit_killable`; `fs/nfs/write.c:nfs_wait_on_request` |
| With FUSE over io_uring a request read holds its slot until its reply | `fs/fuse/dev_uring.c` **[I]**: the slots must outnumber the parked requests, or parking stops the cached ones too. Interrupts and forgets still come by `/dev/fuse` |

So cancelling through io_uring helps neither a disk that
spins up nor an NFS server that is away. What helps is to answer the caller and
let the call finish alone.

A stuck thread keeps the process, and so the instance lock, until its call
ends. No second dcfs can start on the cache while an old change may still
reach the backing **[I]**.

C++ coroutines: Google's guide allows only an approved library and says "Do
not roll your own promise or awaitable types" (`cpp#coroutines`). dcfs has
none, so (b) needs a ruling and a new dependency.

## Appendix C: the models

| Model | Overlap | Left out |
|---|---|---|
| `dcfs.tla` with its modules | requests meet at every backing call, with sync points, interrupts and crashes; `MC_nolock*.cfg` without the kernel's directory lock | each child's own attributes; a listing's reads are one step; the pruning of the guards' table; listings that merge (Appendix D) |
| `dcfs_atime.tla` (files) | `MC_atime_concurrent.cfg`: two slots, no crash | a mapping of a relinked object |
| `dcfs_sync.tla` | changes run between a sync point's steps | |
| `lifetime.tla` | none: a request is one step, a removal two | forgets, opens and lookups that meet |
| `writeback.tla` | one request at a time; one change of an object outside the model beside a point | step 2 of this note |
| `durability.tla` | none: "Requests do not overlap" | the durable point inside another request |
| `reval.tla` | none | |
| `kcache.tla` | an attribute read beside a change; `drop_at_open`'s order | the other drops are one step with their change |

Step 1 needs `overtake.tla` and nothing else changed: cached reads inside one
request are fewer overlaps than `dcfs.tla` already allows, and in
`lifetime.tla` a parked forget is a later one, which it allows at any time
**[I]**. The request that parks is the new thing no model has. Step 2 needs
`lifetime.tla`, `reval.tla`, `durability.tla` and `kcache.tla` to let
requests meet.

Trace validation needs no new kind of trace: the forged tests already record
one request inside another.

## Appendix D: the listing merge on `step-F818`

Read there: `docs/plan/notes/f818-listing-merge-2026-11-18.md` (your words),
`formal/dcfs_base.tla:ListingMayRecord`, `formal/readdir_handles.tla`, the
`MC_merge*` configurations, and the design text. The branch has the model and
the design, tip of 2026-12-07. Its code still answers `EAGAIN`.

**Still holds:**

- The decision, and its reason: a listing that waits can be starved by a stream
  of changes, and a change by a stream of listings.
- The ground it stands on. Today's phase 1 marks only its own names unknown and
  leaves the rest and the completeness alone (`dcfs/metadata_cache.h`,
  "Each marks only the names it changes unknown"). A name left unknown keeps
  the directory from being listed from the cache (`IsDirComplete`).
- The rule for a name: record it if no change of it was in flight at the
  snapshot, none is now, and none began since.
- `readdir_handles.tla` depends on no other module, so it can move as it is. A
  handle keeps the kind of its first call: rowids from the cache, or the
  backing's own cookies.
- `Trace.tla` keeps today's code beside the design until the code follows
  (`ListingAsToday`).

**To be redone:**

- The model's part. The modules changed much since: `dcfs_atime.tla` alone went
  from 225 to 989 lines. Main has no `nseq` and no `rdBusy`; it answers `EAGAIN`
  (`formal/dcfs_ns_reads.tla:RDFromCode`). Put the merge in again by hand and
  run the ten or so configurations anew; the old state counts mean nothing.
- The code's guard. `CanFill` is per inode. The merge needs a stamp per name,
  bounded as `FillGuards::touched` is, with the same rule after a prune:
  record nothing.
- `PopulateDirectory` in parts written or changed since: names of a refused
  subvolume, which need a stub's row to be answered; names left
  `unidentified`; mount points; rows born dirty; `PruneDentriesNotIn`, which
  must leave out the names it may not record. The branch does not cover them.
- A handle for each open directory. `Opendir` replies none today, and a stream
  handle needs one with a descriptor of its own.
- Fairness. The merge lets every change end only if the lock is fair. The
  branch assumes it (`StrongFairSpec`) and shows the starvation without it
  (`limitations/merge_weak_fairness`). With threads the lock has to provide it:
  this is the FIFO topic. My advice when it reopens: a fair lock, which orders
  short stretches of code, and no queue of whole changes.

**How often it matters.** The kernel holds a directory's lock across a
`READDIR` (`fs/readdir.c:iterate_dir`) and across a change of its names, so the
two do not meet through one mount. What can meet a listing: a change of the
directory's own attributes, its rename within its parent, a prune of the
guards, a lookup that revalidates (row F1076), and, with step 3, a listing
whose caller was killed: its lock is gone and its reads go on.

## Appendix E: found wrong in today's code and text

Read, not reproduced.

1. **A bystander cannot be killed.** Just before a blocking call the drain may
   read one other request ahead (`dcfs/session_loop.cc:Drain`). Its caller can
   then not be killed until the call ends. Left in the kernel it could be. Step
   1 repairs it.
2. **`EINTR` for a signal the program handles**, or a stop and a continue:
   question 3. The README says "a signal", so it is as documented, but not as
   the backing behaves.
3. `docs/design.md`, "What cannot be interrupted yet", says the io_uring
   rewrite lifts it for a disk spinning up and a hung network mount. It does
   not (Appendix B).
4. The same section still says that interrupts go to libfuse, and
   "Rules that hold now" that libfuse allows replies from any thread. dcfs has
   not used libfuse since it reads the device itself.
5. Row F818 told the plan you turned away from; mended 2026-12-23.
6. `remaking_placeholder_` is one request's state in a shared member. Harmless
   today; wrong with any overlap.
