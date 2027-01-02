---
id: rule-write-through-phases
kind: local
mechanized: none
audience: [author, protocol, correctness]
strength: rule
section: write-through-phases
order: 10
layout: block
title: The write-through protocol
index: protocol
index_order: 110
index_text: Every mutation is three phases: mark unknown durably, make the backing syscall, record the result.
---

Before the backing syscall of a mutation, dcfs must mark each changed record
unknown. Before the reply of a mutation, dcfs must record the new state in a
single transaction. When dcfs does not record the new state, the record must
stay unknown. After a successful backing syscall, dcfs must not report a cache
failure. A create that lacks a row may report `EEXIST`. A commit must not add a
transaction to a request without the approval of russ.

<!-- background -->

Every mutation runs in three phases:

```
 phase 1   one transaction, committed durably before the syscall:
           mark the records the mutation will change "unknown",
           insert the affected inodes into `dirty`
               |
 phase 2   the backing syscall(s), as the caller where it matters
               |
 phase 3   the backing reads (attributes, side-effect xattrs), with
           the mutation in flight; one transaction recording the new
           state; the mutation's end; then the reply
```

### Phase 1

`BeginMutation` runs the "mark unknown" writes and inserts the
affected inodes into `dirty`, in one transaction committed with
`sqlite3::Durability::kSync`: `PRAGMA synchronous=FULL` just before
`BEGIN` and `synchronous=NORMAL` again after `COMMIT` (SQLite refuses to
change it inside a transaction). With WAL and `FULL`, the commit fsyncs the
WAL. The phase 1 of each mutation kind is one named function:

| Mutation | Phase 1 (`Begin*`) | Dirty |
|---|---|---|
| create, mknod, mkdir, symlink | the new name unknown; parent's attributes unknown | parent (the new child is added in phase 3) |
| unlink, rmdir | the name unknown; parent's and child's attributes unknown (after verifying the resolved child, see below) | parent, child |
| rename (incl. `RENAME_NOREPLACE`, `RENAME_EXCHANGE`) | both names unknown; attributes of both parents, the source and any replaced target unknown | all of those |
| link | the new name unknown; new parent's and source's attributes unknown | new parent, source |
| setattr, writable open, fallback write, fallocate, copy_file_range (its destination), an ioctl that sets flags | attributes unknown; side-effect xattrs unknown; an explicit access time on a directory or symlink also drops its cached stamp (`BeginAtimeSet`) | the inode |
| setxattr, removexattr | that one xattr name unknown; attributes unknown (ctime changes) | the inode |

**The fast path.** If every inode a phase 1 names is already durably
dirty since the last sync point (tracked in memory in
`Context::dirty.durable`), the transaction commits at normal durability:
recovery after a crash will forget all of those inodes' state anyway, so
nothing this phase 1 writes needs to survive a power loss. A burst of
creates in one directory costs one WAL fsync, not one per file, writable
creates included since step 23.11 (their new rows are born durably dirty:
"Born-dirty create" below).

### Phase 2

The backing syscall, through `backing.h`. Syscalls whose outcome depends on
who makes them run with the caller's filesystem credentials (see
[Caller credentials](#caller-credentials)). A failure is replied as is,
after re-resolving the names phase 1 made unknown (one probe each).

### Phase 3

One transaction records the outcome (row F1513; russ, 2026-12-13: "I
agree. Do it, and make sure there's a ratchet that prevents more
transactions being added"; the model's `Phase3OneCommit`): the new dentry
state (present or absent), the new child's row (made dirty too), a
read-back xattr value, and the attributes of every object the mutation
changed, read before the transaction by a `statx` with the mutation still
in flight. Its writes that are not fills themselves are made only if the
mutation still `Owns()` the object, each under its own guard, meaning no
other mutation of it began since this one's phase 1 and none is in flight
(see [Concurrency](#concurrency-today-and-with-coroutines)); otherwise the
record stays `unknown`. Each record is a step that fails alone
(`Phase3Step`): it is undone and logged, and the rest is
recorded. A failure SQLite answers by rolling the whole transaction back
(a full disk, an I/O error) records nothing, as a crash right after the
syscall would. The mutation ends after the commit, and memory that mirrors
a record (the removed-object records, `Context::dirty.durable`) changes
only once it committed. `dcfs/transaction_counts.txt` holds the
transactions each request makes, which only fall without russ.

**Once phase 2 has succeeded, nothing is replied as a failure.** A
phase-3 error is logged at ERROR and leaves what it did not record
`unknown` (`LogPhase3Failure`, `backing.h`). Replying an error for a
rename that happened would make the caller believe nothing changed and
leave the kernel's own dentries wrong.

The one exception is a create (create, mknod, mkdir, symlink) whose new
row cannot be recorded (or, for a create, whose open cannot be set up),
for instance because the cache database's disk is full: its reply must
name the object by a row. If its probe found the object, it is replied as
`EEXIST`, which is true now (`CreatedButNotCompleted`, step 11.4), and so
is a probe that failed otherwise (a failing backing filesystem, `EIO`);
only a probe that found the name gone again before any `statx` saw the
object replies its `ENOENT`, which is then true. Any other error left the
kernel
with the negative entry of the `LOOKUP` it made before the create, which
answered `ENOENT` for the new file for as long as the kernel kept it, which
never expires (`enospc_cache_test` showed it); on `EEXIST` the kernel drops it
(`fuse_invalidate_entry`, `fs/fuse/dir.c`, Linux 6.6), so the next lookup
asks dcfs, which resolves the name (unknown since phase 1). A caller that
retries on `EEXIST` with another name (`mkstemp`) can leave an empty
object per retry on the backing filesystem while only phase 3 fails (a
limitation of `docs/limitations.md`); dcfs does not fail later creates in phase
1 for it,
since a cache disk that cannot record phase 3 rarely lets the next
phase 1's durable commit through, and that ends the loop with `ENOSPC`. A create whose
row was recorded but whose attributes cannot be refreshed is replied as
done, with the row's last attributes and a zero attribute timeout
(`EntryAfterPhase2`), as a link is.

**A create or a link that the backing fails with its name made** (rows F3207 and
F3227) is replied as `ESTALE`, if the re-resolve after the failure does not find
the name absent, or is interrupted (`DirCacheFS::AnswerToFailedMake`,
`AskedAgain`). ext4 can fail a create so (`fs/ext4/namei.c:ext4_add_nondir`,
Linux v6.18), and a soft NFS mount any make whose answer was lost. The kernel
then makes the program's call again, once, and looks the name up first. That
`LOOKUP` gets the backing's error (`TakeFailedMake`), which the program gets,
and the kernel drops its absent entry. The error waits for the thread that sent
the make, and any other request of that thread drops it, but those of the walk
to the name, and those that the kernel sends with nobody waiting: of these one
may come now for what the thread did before, such as the `RELEASE` of a file
(`formal/failed_make.tla`). The backing's own error is the
reply, and the kernel keeps the name as absent until it is asked to make it once
more, where nobody makes the call again: bind(2) of a Unix socket, and a kernel
thread, such as nfsd's. An overlayfs with its upper layer on dcfs gets the error
too, by repeating the make, but keeps the name as absent itself. A make that
failed with `ENOENT` is not asked again: the `LOOKUP` that got that error would
have the kernel make the name once more. dcfs assumes that no backing fails with
`ENOENT` and makes the name.

**A read whose record fails is answered.** What a request read from the
backing it replies, whether or not the cache could record it
(`AnswerUnrecorded`, `backing.h`): attributes, a symlink's target, xattrs,
and that a name is not there. The record stays `unknown`, and the next
request that needs it reads again. A reply that cannot do without the record
still fails: a name that is there is answered with a node id, which is its
row's, and a listing with offsets, which are its rows' numbers. So does an
open, which records its hold first ([access
times](/docs/design.md#access-times)).

**Phase 3 never removes dirty rows.** Only a sync point does.

**Born-dirty create** (step 23.11; russ, 2026-10-09: "mirror the way a
real filesystem works as much as possible (files are created dirty until
fsync or dirty_writeback)"; checked in the model first). A create's phase
3 inserts the new row and its dirty mark in one transaction at normal
durability (`RecordNewChild`), so every state a crash may leave
holds the row with its mark, or no row, and with no row the cache claims
nothing about the object (its name is covered by the parent's mark,
durable since phase 1). Such a row therefore counts as durably dirty
(`Context::dirty.durable`), and a `BeginWriting` right after the create (a
writable create, `O_CREAT` with writes) needs no WAL fsync of its own: a
burst of N writable creates in one directory costs one WAL fsync, not
N + 1 (the slope test's create bound). The row stops being dirty as any row
does, at a sync point that covered it. Not only `BeginWriting`: every
phase 1 within the interval that names only durably dirty rows takes the
fast path, so an unlink, a rename or a setattr of the new object, or a
create inside a new directory, commits without a WAL fsync too, sound by
the same argument. Two rules come with it, both found by the model
(`formal/README.md`, "Born-dirty create"):

- Only a row that phase 3's own transaction inserted is born dirty in that
  sense (`UpsertResult::created`; the model's `BornHere`). A lookup or a
  listing of the parent may have inserted the row first, and a sync point
  may have cleared that row's mark since; a crash may still leave it
  clean, so `BeginWriting` then commits with a WAL fsync as before.
- A row that a fill (`RecordChild`, for a lookup or a listing) inserts
  while its parent is in the dirty set is born dirty too, in the fill's
  transaction. Without it the fill records the new object's row clean and
  valid (its fill guard was never touched), and a power loss that loses
  the create, which no `syncfs` has covered yet, leaves a clean row with
  the attributes of an object that does not exist, answered by nodeid (an
  NFS handle's `LOOKUP(".")`, a `GETATTR`) until an open finds it gone:
  without the kernel's directory lock between a create's syscall and its
  phase 3 (the 12.12 audit's G5), and with it, today, after a daemon crash
  between a create's syscall and its phase 3 **or** after a phase 3 that
  fails after the syscall (`CreatedButNotCompleted` replies `EEXIST` and
  the kernel drops its negative dentry), followed by a lookup of the name
  before the next sync point (the parent stays dirty; nothing is in
  flight). The exposure is by nodeid only: an NFS client's or a saved
  handle's `LOOKUP(".")` and `GETATTR` serve the valid attributes of an
  object that is gone until an open or a readdir of it gets `ESTALE`;
  lookups by path and listings stay correct, since the parent's mark is
  durable and recovery forgets its names; the row is never swept (its
  `nlink` is not 0) nor probed (it is not dirty); the window is a power
  loss before the backing filesystem commits the create and before the
  next sync point. A parent with a create in it that a crash may still
  lose is always in the dirty set, so the rule catches every such row; its
  cost is one dirty row, and at a crash's start one probe, per child first
  recorded in a directory changed since the last sync point (the
  directory's mark is read once per fill transaction, and only when the
  fill inserts a row); step 26.4b measures it as "create, then a cold
  listing of a 100k directory, then a crash". Only a mutation's mark
  counts (an atime-only row says nothing about creates). A row a fill
  inserts is not counted as durably dirty, although the argument for a
  phase-3-born row would hold for it too (its mark is in the commit that
  inserts it): a conservative choice, since the case is rare and the
  model has no such rule; a writable open's phase 1 on it still syncs.
  The two rules the audit proposed (record a child's attributes
  only when the parent's fill is allowed; mark the row only when it is
  refused) both miss the daemon-crash and failed-phase-3 cases.
- `ParentOf`, the other fill that inserts a row (a directory's parent,
  read through `..`, when its dentry is unknown), cannot see the
  grandparent's mark, and marks every row it inserts. Through dcfs no
  such row can be of a create that is not durable yet (a directory is
  created in, or renamed into, a directory by its nodeid, so that one's
  row exists first); an out-of-band move into a directory whose create's
  phase 3 never ran can, and the mark is cheap next to the exposure. Not
  measured yet: on this read path the mark can make a sync point run that
  nothing else needed; a narrower rule (mark only under a marked
  grandparent) costs an `openat` and a `statx` more, and waits for a
  measurement that shows the sync points matter.
- Every insert into the dirty table stamps its new row with the next value
  of `Context::dirty.seq`, the table's clock, and a sync point's snapshot
  (`BeginSync`) is that clock alone: `ClearDirty` deletes only rows stamped
  at or before it, so it keeps a mark that a fill or `RecordTmpfile` added
  after its snapshot without moving a fill guard (the 12.12 audit's G15),
  and no sync point holds the dirty set in memory (row F150).

**Kernel caches after dcfs's own mutations.** The kernel marks the
parent's attributes and dentries stale for the operations it forwards
(`fuse_dir_changed`, `fuse_update_ctime`, `fuse_entry_unlinked`), but
without moving their `attr_version`, so a `GETATTR` answered before the
change could be installed after it, and not at all on an error reply. So
dcfs drops the kernel's attributes of every inode a change through it
touched, success or not, and at a writable open
(`DirCacheFS::DropKernelAttrs`: `FUSE_NOTIFY_INVAL_INODE`, attributes
only; `dcfs/kernel_cache.h`; `formal/kcache.tla`'s `drop_after_change`,
`error_paths` and `drop_at_open`). It sends no other notification.

### Row lifetime

Removing a dentry never deletes an inode row by itself, because the number
of cached dentries is not the link count (only some links may be cached).
After an unlink or a rename over an existing file, phase 3 applies the rule
(`DirCacheFS::ReadRemoval`): if dcfs holds an open of the file, its
attributes are read from that descriptor and the row is kept until the
last release,
which deletes it if the link count is then 0; otherwise the row is deleted
if the backing object is gone or has no links left. A removed directory's
row is deleted at once; but below a name of `mountpoints`, where a
native program may have put another at the name just before, only if the
directory is read and has no links left. Attributes with `nlink` 0 are never
recorded as current, so a crash cannot leave a row serving a deleted file as
current.

**Removed objects the kernel still references.** The kernel can keep a
nodeid after its object is removed: a process's working directory, an
`O_PATH` descriptor, a dentry still in use. It keeps sending requests for
it (`GETATTR` for a `stat`, `OPENDIR` for an open of `.`, `GETXATTR` for
its ACLs) until its last `FORGET`. dcfs counts the kernel's lookups in
memory (`lookups_`: +1 for every entry reply that hands out a nodeid --
lookup, mknod, mkdir, symlink, link, create, and readdirplus entries other
than `.` and `..`, which the kernel does not count -- and -n for every
`FORGET`). Before the backing syscall of an unlink, rmdir or rename-over,
dcfs opens an `O_PATH` descriptor on the object if the kernel holds its
nodeid. If the object turns out to be gone (or, for an open file, at its
last release), its row is still deleted at once, but the descriptor and a
copy of the row go into an in-memory record (`removed_`) that answers the
kernel's reads (attributes with `nlink` 0, xattrs, a symlink's target,
`statfs`) until the last `FORGET` closes it. The descriptor keeps the
backing object alive exactly as the kernel's reference would on a local
filesystem. If the cache refuses the delete of the row, the descriptor
waits with the delete (`PendingDeletes`) for the next removal or the stop:
until then the row's handle reaches the object because the descriptor keeps
it. So it does if the object could not be read and its
row's count says nothing: the next removal reads it again.

Nothing about such an object is in the database, so nothing about it
survives a crash or a restart (the kernel of a new mount holds no
nodeids), and an NFS handle to it fails with `ESTALE` as it should: the
`.` lookup that resolves a handle uses the cache rows only.

**Changing a removed object** (step 23.2) works as on the backing
filesystem: `SETATTR` (truncate, chmod, chown, utimes), `SETXATTR`,
`REMOVEXATTR` and `FSYNCDIR` are applied through the record's descriptor
(`SetAttrFd`, `SetXattrFd`, `RemoveXattrFd`, `FsyncDirFd`: the
same calls and credential rules as for an object with a row, reaching it
through `/proc/self/fd` instead of a handle), and `OPEN` (an open of
`/proc/<pid>/fd/<n>` of an `O_PATH` descriptor on an unlinked file)
reopens it through the descriptor and registers it for passthrough like
any open (`MakeBackingFile`); its writes, `FSYNC` and `RELEASE` work as
for any open file, minus the cache bookkeeping. None of these has a phase
1 or 3, and the record needs no tri-state of its own, because the record
caches nothing that can change: every read of the object (attributes,
xattrs, a symlink's target) goes to the descriptor (a `statx` or
`getxattr` of an inode the kernel already holds in memory, no disk
access), so a change leaves nothing stale behind, and a crash loses only
the record, which is in memory and which a new mount never needs. (The
protocol model is unaffected: it has no child objects' attributes.)
`LINK` of a removed object links the descriptor its record holds
(`linkat` with `AT_EMPTY_PATH`, step 23.9: `DirCacheFS::LinkRemoved`), so
the answer is the backing filesystem's own: `ENOENT` for a file with no link
left (`vfs_link` refuses one unless `O_TMPFILE` made it linkable), `EPERM`
for a directory, and success for an `O_TMPFILE` file opened without
`O_EXCL` and closed unnamed while the kernel still held it (an `O_PATH`
descriptor through `/proc/self/fd`): its last release retired its row into
a removed record (`RetireRemoved`), and the kernel's inode is still
`I_LINKABLE`. Its phase 1 is a create's (the name and the new parent's
attributes unknown, the parent dirty: the object has no row a link could be
recorded against). After a failure, the name is resolved again; after a
success, phase 3 records it as `RecordNewChild` records a created object
(`RecordRelinked`): the object's row comes back under the record's
nodeid and FUSE generation (`ReinstateInode`), the name links to it
if the mutation still owns the parent, and the row is dirty, in one
transaction, with no interruption point after the syscall; the record goes.

An unlinked file that dcfs itself still has open keeps its row until the
last release (above); changing it goes the ordinary way, by handle:
`open_by_handle_at` does reach an unlinked inode while something holds it
(the backing filesystem finds it in its inode cache; checked on ext4, xfs
and btrfs by `RemovedTest.ChangingAnUnlinkedOpenFileAnswersAsTheBackingDoes`).
