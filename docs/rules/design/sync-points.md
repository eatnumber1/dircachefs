---
id: rule-sync-points
kind: local
mechanized: none
audience: [author, protocol, correctness]
strength: rule
section: sync-points
order: 10
layout: block
title: Sync points
index: protocol
index_order: 140
index_text: FSYNC and FSYNCDIR are a file's sync points and run no syncfs; the periodic sync point runs syncfs (russ, 2026-10-18).
---

A sync point is a point where something is made durable. The **periodic
sync point** runs `syncfs` of the backing
filesystems, `ClearDirty` if the dirty set may be non-empty, then the
cache's durable point (below). The kernel's `FSYNC` and `FSYNCDIR` are
**a file's sync points**: the backing fsync, then the cache's durable
point, and no `syncfs`. How soon a dirty row may drive the periodic sync
point's `syncfs` is set by the rule [A dirty row drives no syncfs before
the kernel's own writeback](/docs/rules/design/dirty-row-no-sooner.md).

`SyncBacking`: `syncfs(2)` on every mount fd, each checked for the
two known successes that made nothing durable (a filesystem that went
read-only during the run, and a stopped ext4 on Linux 6.12 or a stopped
f2fs, whose root then fails `fsync(2)`: [A crashed backing
filesystem](#a-power-loss-or-kernel-crash)), then, if all succeeded, empty
the dirty set in one transaction, except inodes with an open outstanding
(the kernel may still be writing to them, or reading them, through
passthrough) and rows the `syncfs` may not cover. On a failure nothing is
cleared. The fsync of a writable source's root, made unless the source is
an ext4 on Linux 6.13 or later (there a stopped ext4's `syncfs` fails
itself), costs a busy ext4 one journal commit per sync point, and an idle
one nothing: ext4 forces a full commit for an fsync of anything but a
regular file (`ext4_fsync_journal`, `fs/ext4/fsync.c:104-109` at v6.12),
and with no running transaction that commit has nothing to do.

A dirty row may go only once a `syncfs` that began after its mutation's
backing syscall has returned. So the sync point first takes a snapshot
(`BeginSync`: the fill guards' clock and the dirty set), then runs
`syncfs`, then (`ClearDirty`) removes only rows that were in the
snapshot and whose inode no mutation began or ended since the snapshot or
has in flight (`CanFill`'s test). A row added after the snapshot, or whose
inode a mutation was changing meanwhile, waits for the next sync point.
Today nothing runs during a sync point; under coroutines a mutation may
issue its syscall while the sync point waits on `syncfs`, or the sync point
may run while a mutation waits on its syscall (the model's finding
`sync_during_mutation`). If the fill guards were pruned since the snapshot
(their floor passed it), every row stays.

Writes through a writable open count the same way. dcfs never sees them
one by one: they lie between the open's phase 1 (`BeginWriting`) and the
last writable `Release`. So a row stays if its inode was open for writing
at any moment between the snapshot and the clear: open at the snapshot
(the snapshot lists `Context::open_for_write`), open at the clear (the
writable opens outstanding then), or opened or released in between (both
are guard events: `BeginWriting` is a phase 1, and the last release calls
`EndWrites`, which advances the clock and touches the inode before
the release records anything). Without that, a release while the sync
point waits on `syncfs` could let the clear drop the row of a file whose
last writes the `syncfs` did not cover, and a power loss could then keep
the attributes the release recorded and lose the writes. The snapshot of
the writable opens is a backstop: the guard event alone covers a release
after the snapshot.

Reads need no such rule (step 23.8; unknown on read, row F1630): the
backing filesystem stamps a read's access time in memory and writes it
back lazily, but a held file's attributes are unknown until its last
release, so a sync point clears its row like any other, and that release's
record marks the row dirty again and touches the inode (`MarkAtimeDirty`),
so that a sync point whose snapshot came before it keeps the row
([Access times](#access-times)).

When nothing moved during the sync point (the guards' clock is where the
snapshot left it and no mutation is in flight, which is every sync point
today), `ClearDirty` empties the table in one statement and puts back the
kept rows: every row then is in the snapshot and passes the per-row test,
so the result is the same, without a statement per row.

Sync points run:

- after the reply of the first request that ends the kernel's writeback period
  (`vm.dirty_writeback_centisecs`, 5 s by default) or more after the previous
  sync point (`DirCacheFS::RunDueSyncPoint`, which the session loop runs after
  each request, `RequestHandler::AfterRequest`); its backing half (`syncfs`,
  `ClearDirty`) only for a row past the kernel's expiry for its kind ([A dirty
  row drives no syncfs before the kernel's own
  writeback](/docs/rules/design/dirty-row-no-sooner.md);
  `DirCacheFS::SyncDue`), and it ends with the cache's durable point (below).
  A period of zero is the kernel's periodic writeback turned off, and dcfs
  runs no periodic sync point then (russ, 2026-12-18: "No periodic sync"): one
  runs only after a request that finds a row due, at most once an expiry, and
  with an expiry of zero not again after a failed `syncfs` until a row is
  added (`formal/durability.tla`'s `NoPeriodicPointAtZero`);
- never at the stop, nor at a start, except the first one of a fresh
  cache, which owes one `syncfs` (`SyncIfOwed`). The stop (`FinishRun`) makes no
  request to the backing device: "One thing we should optimize around
  here is avoiding spinups during shutdown. Because the shutdown may be an
  emergency one due to a power outage, and spinning up is a large power
  draw." (russ, 2026-12-22). So an unmount says nothing about whether what
  was written is on the backing's disk. russ, 2026-12-22, asked whether
  dcfs may stop syncing the backing at an unmount: "Yes, drop it. It
  matches better my personal expectations of dcfs, which is that
  unmounting it states nothing about the durability of data in the
  backing". The stop leaves the dirty set as it is ("we're
  allowed to have dirty sets that live indefinitely"), and is clean
  unless a writer's hold outlives it. The next start on the same boot
  over the same instance of the backing filesystem (the unique mount id
  of SOURCE's mount) carries the rows as they are, as if dcfs had never
  stopped, with no request to the device either; any other start
  recovers them ("Ok to your option 2 recommendation", russ, 2026-12-22,
  then without the start's sync: the model needs none,
  `formal/dcfs_steps.tla`'s `StartTrusts`).

The kernel's `FSYNC` and `FSYNCDIR` are sync points that run no `syncfs`
(step 25.28b, russ's decision: a caller that asks for an fsync does not
expect a `syncfs`). dcfs passes the fsync through (`FsyncFd`, `FsyncDir`)
and, before the reply, makes the cache durable (its durable point, below)
if anything committed since the last one: what dcfs cached about the file,
its inode number (which an NFS client's handle carries) among it, is then
as durable as the file. Nothing more: no `syncfs`, the dirty set stays
until the next sync point, and the period goes on from the last one. The
caller gets exactly what the backing filesystem's own fsync gives
(`formal/no_stronger/` pins what that leaves possible, such as a new
file's entry lost after the file's fsync under Ferrite's ext4 model), and
an fsync costs the backing fsync and at most one fsync of the cache's WAL
(`syscall_budgets.txt`'s `fsync` and `fsync-clean`).

An `atime` row does not make a sync point run on its own until it is
older than the kernel's dirtytime expiry: the sync point's `syncfs` would
force the backing filesystem's lazy write-back of access times, which an
operator who mounts it `lazytime` deferred on purpose (the kernel writes
them back after `/proc/sys/vm/dirtytime_expire_seconds`, 12 hours by
default, and dcfs lets them drive a sync point from then on), and a
spin-up for an access time is what dcfs exists to avoid. Such rows are
cleared by a periodic sync point that runs its backing half (for a
mutation's row, or their expiry), or, after a crash, a reboot or a
remount of the backing, recovered (their attributes only:
[Access times](#access-times)), staying dirty across the restart until then.

**The clock.** dcfs reads the time only through `Context::clock`, an
`absl::Clock`: the real clock in production, an `absl::SimulatedClock` in
the tests (step 26.10). There are three readers: the periodic sync point
(`DirCacheFS::RunDueSyncPoint`, against `Context::writeback`), the relatime
stamp of a directory's or symlink's access time
([Access times](#access-times)), and a subvolume placeholder's modify and
change times (`DirCacheFS::PlaceholderAttr`, as btrfs stamps them).
`absl::Now`, `clock_gettime`, `time` and
`gettimeofday` are banned from the shipped binary (`tools/banned_symbols.txt`)
and from the sources (`//tools:style_checks_test`). The kernel's own clock is
not ours: the times a backing filesystem stamps (including `UTIME_NOW` in
`backing.cc`'s `utimensat`/`futimens` calls) stay the kernel's. The period
and the expiries are measured on that real (wall) clock, so setting the
system clock forward brings the next periodic sync point early and setting
it back delays it.

dcfs serves requests one at a time in its blocking session loop
(`SessionLoop`, `dcfs/session_loop.h`: libfuse's loop plus the interrupt
drain), which wakes only for a message, so sync points have no timer: an
idle daemon keeps a non-empty dirty
set until its next request, and unsynced cache commits until that or its
shutdown. That is safe; it only makes the re-read after a crash larger.
(libfuse 3.18.2 has no `SYNCFS` handler, and the kernel sends `SYNCFS` only
where `fc->sync_fs` is set (`fs/fuse/inode.c:fuse_sync_fs`, Linux v7.3-rc7): on
fuseblk mounts (`fs/fuse/inode.c:fuse_fill_super_common`, since d3906d8f3cee in
v6.18) and virtiofs (`fs/fuse/virtio_fs.c:virtio_fs_get_tree`), not on a
`/dev/fuse` mount like dcfs's.) A caller's `syncfs(2)` of a dcfs mount
therefore returns 0 and makes nothing on the backing durable, and so would a
read-only remount of it, but that the helper asks the daemon for a sync point
after it (*A read-only remount syncs*, under the mount helper; README.md,
limitations; row F1643): `sync_filesystem` (`fs/sync.c`, Linux v6.12 and
v7.3-rc7), which `syncfs` runs and so does the remount
(`fs/fuse/inode.c:fuse_reconfigure`; `fs/super.c:reconfigure_super` runs none
itself, each filesystem's reconfigure does, as `__ext4_remount` and
`xfs_remount_ro` do natively), writes back the dirty pages of the FUSE
superblock's inodes, which with passthrough are none
(`fuse_passthrough_write_iter` writes into the backing file's page cache
through `backing_file_write_iter`), and its `fuse_sync_fs` returns at
`!fc->sync_fs`; the FUSE superblock has no block device to flush. `fsync` and
`fdatasync` do reach the backing (`fuse_fsync_common` sends `FUSE_FSYNC` or
`FUSE_FSYNCDIR`, which `DirCacheFS::Fsync` and `Fsyncdir` pass on as `FsyncFd`
and `FsyncDirFd`), and so does `sync(2)` (`ksys_sync` runs `sync_inodes_one_sb`
and `sync_fs_one_sb` over every superblock with `iterate_supers`, the backing's
among them). An unmount of dcfs does not: `generic_shutdown_super` syncs only
the FUSE superblock, `DESTROY` goes only to fuseblk servers
(`fuse_init_fs_context` sets `ctx->destroy` for them alone), and `FinishRun`,
which libfuse's end of the session (`fuse_session_destroy`, 3.18.2) leads to,
makes no sync of the backing.

**The cache's durable point** (step 25.28b; `DirCacheFS::MakeCacheDurable`).
Fills and phase 3s commit at `synchronous=NORMAL`: in the WAL, not fsynced.
Without more they would become durable only at the next kSync commit (a
mutation's phase 1) or at SQLite's autocheckpoint, every 1000 pages, so on
a read-mostly server a power loss could take away hours of fills, which
recovery then reads again from the backing, spinning its disks up. The
durable point is one fsync of the WAL (`sqlite3::Connection::MakeDurable`:
SQLite's `SQLITE_FCNTL_JOURNAL_POINTER` gives the WAL's file, and its
`xSync` the fsync), made only if anything committed since the last one
(`CommittedSinceDurable`, SQLite's data version). A commit's frames are in
the WAL by the time it returns, and SQLite's recovery keeps every frame up
to the last commit frame whose checksums hold, so once the fsync returns
every commit so far survives a power loss, the dirty set's clearing
included, as long as no earlier fsync of the WAL failed (below). It is no
checkpoint: copying the frames into the database file
fsyncs that file too, and the next commit then restarts the WAL with an
fsync of its header, three fsyncs where one does. The periodic sync point
makes one, after its backing half if any; an `FSYNC` or `FSYNCDIR` makes
one before its reply. With nothing committed neither does, and no backing
syscall is made for a durable point alone, so the periodic sync point
costs at most one cache fsync per period.

The bound: a request that starts while a commit a power loss could lose is
one period old ends with every commit durable
(`formal/durability.tla`'s `BoundAtRequestEnd`, with no exception: a
durable point that fails ends the daemon, below). So, counted at
requests, a power loss loses only about the last period of cache commits
before the last request's start. With the kernel's periodic writeback off
there is no period and no bound (`limitations/durability_zero_period.cfg`).
`fault_power_test`'s `lag` and `lagclean`
scenarios show, on real disks, a fill older than the period surviving a
cut and one after the sync point lost; `sqlite_durability_test` judges the
crash states around an `FSYNC`'s and a periodic sync point's durable
points.

Between requests there is no such bound (`limitations/durability_idle.cfg`:
a commit, then time passing with no request): an idle daemon's last
commits wait for its next request. What a power loss can take away in that
window is cache rows only, which recovery reads again from the backing.
The one effect a user can see is on inode rows minted then (by lookups and
listings): an NFS client holding a handle to one gets `ESTALE` after the
restart (README, "Shutdown, crashes and restarts").

The request that finds the periodic sync point due does not wait for it
(row F3061): a `GETATTR` answered from the cache would otherwise wait for a
sleeping disk. It runs after the reply, whole, and before dcfs serves the
next request. A request that arrives meanwhile does wait for it (dcfs has one
thread), and cannot be interrupted while it does. An `FSYNC`'s durable point
does make its caller wait: the caller asked for durability.

A durable point that fails (the cache disk's I/O error) fails an `FSYNC`
or `FSYNCDIR` with `EIO` (what dcfs cached about the file may not survive
a power loss), and is logged at ERROR at a sync point. Nothing marked its
commits durable, and no later durable point can: Linux reports a
writeback error to one fsync only: "After an error has been reported on
one request, subsequent requests on the same file descriptor should
return 0, unless further writeback errors have occurred"
(`Documentation/filesystems/vfs.rst:718`, Linux v7.3-rc7), and the pages
the failed writeback could not write may never reach the disk (ext4, for
one, records the error and ends the folio's writeback without dirtying it
again, so nothing writes it later: `fs/ext4/page-io.c:114`). SQLite's
recovery stops at the first frame whose checksum chain breaks, so every
commit after the gap would be lost with it, kSync commits included, and
their phase 1s' dirty marks with them: stale entries. The failure may also
be a COMMIT's (a kSync one fsyncs the WAL: `Connection::RunTransaction`
keeps it), SQLite's own checkpoint after a commit (every 1000 WAL frames),
which fsyncs the WAL before it copies a frame (SQLite's hook for it drops
the checkpoint's result, `sqlite3WalDefaultHook`, `main.c`, SQLite 3.53.4,
so dcfs runs that checkpoint from a wal hook of its own that keeps a
failure of the cache's storage: `CheckpointAfterCommit` in
`dcfs/sqlite.cc`), or the clean shutdown's checkpoint
(`Connection::Checkpoint`).

So the first failure poisons the cache (step 25.28d; russ, 2026-10-17:
"I care about a simple codebase in addition to all the other properties.
What we're talking about here should be extraordinarily rare. Let's do a
blanket poison."). The cache database's connection holds it
(`sqlite3::Connection::StorageFailure`, row F1581): every later durable
point returns it without fsyncing, and a kSync transaction is refused with
it before it begins, so no request after it is told of a durability dcfs
cannot give. An `FSYNC`'s or `FSYNCDIR`'s durable point, or a phase 1,
that fails replies `EIO`; the periodic sync point's durable point runs
after its request's reply, and SQLite's checkpoint after a commit that
stands, so those requests' replies are their own. The session loop serves
nothing after that request (`SessionLoop::SetEndCheck`, main.cc), the
stop's order runs (the FUSE connection aborted, then
`SessionLoop::Finish` runs `Destroy`, which records nothing:
`FuseDispatch::Destroy` returns at once on a storage
failure), with no clean shutdown, and the connection closes without
SQLite's checkpoint on close. Then, with the
instance lock still held, dcfs renames `dcfs.db`, `dcfs.db-wal` and
`dcfs.db-shm` to `*.poisoned`, the database first, over an older set
(russ: "Maybe rename it to a .poisoned file for forensics at a later
time"), logs where they went, and ends with exit status 32: a failed
`Status` returned up to and out of `main()` (russ, 2026-12-17: "because
the runtime state of the program isn't corrupt (e.g. we're still the
right user) we can do this by returning all the way up to and from
main(). So no _Exit or exit() call. Only a chain of failed Status."). A
failed rename is logged, and nothing
more is tried. There is no reinitialisation in the process: the kernel
holds inode numbers that live in the database. The next start finds no
database and makes a fresh one (the first mount's path), which syncs the
backing before it caches anything, as every fresh database does: the
dirty marks of the backing's changes went aside with the old one
(`cache_state.sync_owed`; `formal/durability.tla`'s `UnsyncedIsDirty`).
Files the dead mount still holds open are not kept unknown by that start,
whose database has no `held_mounts` row (row F1607; README,
"Limitations"). A power loss
before the rename is an ordinary one: recovery stops at the gap, which
lies after the last durable point that succeeded, and nothing after the
failure was promised durable. `formal/durability.tla` models it
(`poisoned`, `DiscardAndRestart`): `BoundAtRequestEnd`,
`LostOnlySinceSync` and `FsyncedDurable` hold with no exception for
failures, and `known_bugs/durability_poisoned_run_goes_on` shows the run
that served on violating the bound. `test/qemu/guest/poison_cache_test.cc`
fails the WAL's fsync under the daemon.
