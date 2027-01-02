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
index_text: FSYNC and FSYNCDIR are a file's sync points; the periodic sync point makes each filesystem's cheapest proof that what a dirty row stands for is on the disk, and clears a row only by it (russ, 2026-10-18, 2026-12-23).
---

A sync point must remove a dirty row only after a durability proof. A
durability proof must not depend on a time. When a write fails, the sync point
must keep the dirty row. The sync of a durability proof must start after the
last change of the object. The stop of dcfs must not start a sync. Before the
reply of an `FSYNC`, dcfs must make the cache durable. When a sync of the cache
database fails, dcfs must stop. After a cache failure, dcfs must not replace
the cache database. After a cache failure, dcfs must refuse the cache database
until a new boot.

<!-- background -->

A sync point is a point where something is made durable. The **periodic
sync point** makes sure that what old enough dirty rows stand for is on the
backing's disk, takes those rows out of the dirty set, then makes the
cache's durable point (below). The kernel's `FSYNC` and `FSYNCDIR` are
**a file's sync points**: the backing fsync, then the cache's durable
point. When a dirty row is old enough is set by the rule [A dirty row
drives no sync before the kernel's own
writeback](/docs/rules/design/dirty-row-no-sooner.md).

**What a sync is** (`SyncScheme`, `dcfs/backing_filesystem.h`;
`SyncPoint`, `dcfs/sync_point.h`; row F3061). A row goes only by a proof,
never by time or by having seen the kernel write. The proof is each
filesystem's cheapest:

- *any other type, and ext4 without a journal*: an `fsync` of each object with
  a row, all that `fsync(2)` promises. The directories go first, each after the
  one above it: an `fsync` makes no name of the object itself durable. A new
  object needs its own too, since there its directory's may keep the name alone
  (`fs/ext4/fsync.c:ext4_fsync_nojournal`, Linux v6.18);
- *xfs*: the same, and after each `fsync` a `statx` of the root, which fails
  once xfs has shut down (a directory's `fsync` then still returns 0:
  `fs/xfs/xfs_file.c:xfs_dir_fsync`, Linux v6.18);
- *btrfs*: one commit of the filesystem and an `fsync` of each written file,
  whose size may join a transaction only after its data is written; the last
  `BTRFS_IOC_START_SYNC` alone tells whether the filesystem had failed;
- *ext4 with a journal*: each written file's data, then one `fsync` of the
  root, a commit of the whole journal. Its 0 says nothing over a journal that
  aborted while idle, so the rows wait until a change of dcfs's own that must
  start a journal handle succeeds (`DirtyState::proved_at`), which an aborted
  journal refuses. dcfs makes no change for that alone: one waits for as long
  as the filesystem is frozen, and with one thread every request with it.

On `lazytime`, where a time that changed alone stays in memory, each file with
a row gets its own `fsync` on ext4 too.

**What a row needs** is in the table (`dirty.needs`): a *created* object is
durable with its directory's `fsync` where the filesystem keeps the two
together (`BackingFilesystem::name_brings_object`), a *changed* one needs its
own, a
*written* file's data must be waited for, and a *failed* one keeps its row
until another boot. The kernel tells of data it could not write once, so a
later `fsync` that returns 0 proves nothing. A start after a crash of the daemon
takes every written file for a failed one, since the daemon may have been told
and not have marked it; so it does dirty directories where their blocks are
written as a file's are (no journal). Who else is told of such a failure is
`WriteError`'s rule (`dcfs/write_error.h`): each open once, as natively.

**A point goes a step at a time** (`DirCacheFS::RunDueSyncPoint`, at most one
backing sync or one stretch of the table each), and requests run between two
steps. A row may go only by a sync that began after its mutation's backing
syscall had returned: `ClearSynced` keeps the row of an object that a mutation
changed since the sync of it began, or has in flight (`CanFill`'s test).
Writes through a writable open count the same way. dcfs never sees them
one by one: they lie between the open's phase 1 (`BeginWriting`) and the
last writable `Release`, both guard events. So the row of a file open for
writing is left alone (`IsKept`). An object whose sync fails keeps its row and
the point goes on; what a point has tried drives no other until something
changes ([no retry loops](https://github.com/eatnumber1/bedrock/blob/main/docs/rules/style/no-retry-loops.md)).

**A program's own sync** (`DCFS_IOC_SYNC`), and the one a fresh database owes,
is one `syncfs(2)`, two on NFS (`SyncBacking`; below), checked for the known
successes that made nothing durable (a filesystem that went read-only during
the run, and a stopped ext4 on Linux 6.12 or a stopped f2fs, whose root then
fails `fsync(2)`: [A crashed backing
filesystem](#a-power-loss-or-kernel-crash)). It clears rows on xfs and btrfs
alone, those of its snapshot (`BeginSync`, `ClearDirty`), and there no written
file's: a `syncfs` does not say whose data it could not write. If it fails,
every written file is marked failed: it may have used up the file's error.

**On NFS** a `syncfs` may return 0 before the server has put a file on its disk
(the COMMIT is under way), so a sync that dcfs promises makes two: the second
waits for that, and is told if it failed (`formal/nfs_sync.tla`). Two gaps
stay: a server that restarts between them, and a program that changes the page
again before the COMMIT, as beside its own `fsync`. A sync point has neither:
it makes the `fsync` of each file, which waits for all of it, and then one
`syncfs`, and only once that has returned 0 do the files' rows go. The `syncfs`
is for a COMMIT that failed when the client had let go of the file: no `fsync`
is told of that, only a `syncfs` by a descriptor from before it. It does not
say whose data was lost, and it speaks of every program's files on the mount,
so if it fails every written file is marked failed. It also writes back
whatever else the mount has.

Reads need no such rule (step 23.8; unknown on read, row F1630): the
backing filesystem stamps a read's access time in memory and writes it
back lazily, but a held file's attributes are unknown until its last
release, so a sync point clears its row like any other, and that release's
record marks the row dirty again and touches the inode (`MarkAtimeDirty`),
so that a sync point whose snapshot came before it keeps the row
([Access times](#access-times)).

Sync points run:

- when the **sync timer** comes, 10 s after the kernel should have written the
  oldest row's change itself (its expiry and one flusher's period: 45 s after
  the change by default). It is the one timer dcfs has
  ([no timers](https://github.com/eatnumber1/bedrock/blob/main/docs/rules/style/no-timers.md); russ, 2026-12-23: "Yes, I
  approve that one timer."), set only while a change made in this run has not
  been tried (`PeriodicSync::SetSyncTimer`). It is there for the disk alone: the
  kernel has just written, so the disk is awake, where a point at a later
  request might wake it (`formal/writeback_clock.tla`). No row is cleared
  because time has passed;
- after the reply of the first request that ends the kernel's writeback period
  (`vm.dirty_writeback_centisecs`, 5 s by default) or more after the previous
  sync point (`DirCacheFS::RunDueSyncPoint`, which the session loop runs after
  each request, `RequestHandler::AfterRequest`); its backing half only for a
  row past the kernel's expiry for its kind (`PeriodicSync::SyncDue`), and it ends
  with the cache's durable point (below). A period of zero is the kernel's
  periodic writeback turned off, and dcfs runs no periodic sync point and sets
  no timer then (russ, 2026-12-18: "No periodic sync"): one runs only after a
  request that finds a row due, at most once an expiry
  (`formal/durability.tla`'s `NoPeriodicPointAtZero`);
- never at the stop, nor at a start, except the first one of a fresh
  cache, which owes a sync of the backing (`SyncIfOwed`). The stop
  (`FinishRun`) makes no request to the backing device: "One thing we should
  optimize around here is avoiding spinups during shutdown. Because the
  shutdown may be an emergency one due to a power outage, and spinning up is
  a large power draw." (russ, 2026-12-22). So an unmount says nothing about
  whether what was written is on the backing's disk. russ, 2026-12-22, asked
  whether dcfs may stop syncing the backing at an unmount: "Yes, drop it. It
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

An `atime` row on a `lazytime` mount does not make a sync point run on its own
until it is older than the kernel's dirtytime expiry: its sync would force the
lazy write-back of access times, which an operator who mounts the backing
`lazytime` deferred on purpose (the kernel writes them back after
`/proc/sys/vm/dirtytime_expire_seconds`, 12 hours by default). On any other
mount the kernel writes them with everything else, and the row waits no longer
than a mutation's (`WritebackSettings::AtimeWait`). A crash, a reboot or a
remount of the backing recovers such rows (their attributes only:
[Access times](#access-times)).

**The clock.** dcfs reads the time only through `Context::now`: in production
`FileClockNow` (`bedrock/file_clock.h`), the coarse clock from which the
kernel takes the times of files, an `absl::SimulatedClock`'s in the tests
(step 26.10). A finer one would put dcfs's stamp of a listing up to a tick
after a change that came later, and relatime would then ask for none at the
next listing, which natively moves the time (`listing_atime_test`). Since
Linux 6.13 a change may have a fine time of its own, later than the coarse
clock in that tick; a listing after it is stamped from the fine clock
(`FineClockNow`, `TouchAtime`), as the kernel's coarse time is never before
the last fine one it gave. There are three readers: the periodic sync point
and its timer (`DirCacheFS::RunDueSyncPoint`, against `Context::writeback`),
the relatime stamp of a directory's or symlink's access time ([Access
times](#access-times)), and a subvolume placeholder's modify and change times
(`DirCacheFS::PlaceholderAttr`, as btrfs stamps them). A read that fails (a
seccomp supervisor's answer, a tracer's) is an error, never a time
(`ClockReading`). A start fails with its errno, and `DCFS_IOC_SYNC` before it
syncs anything. No other request fails over it once it has changed something:
the periodic sync point comes at the first request after the clock answers
again (without a time no timer is set), a listing leaves the access time as it
was, and a lookup of a placeholder is answered with the instance the kernel
holds, or fails where it holds none (`clock_fails_test`). `absl::Now`,
`clock_gettime`, `time` and `gettimeofday` are banned from the shipped binary
(`tools/banned_symbols.txt`) and from the sources
(`//tools:style_checks_test`). The kernel's own clock is not ours: the times a
backing filesystem stamps (including `UTIME_NOW` in `backing.cc`'s
`utimensat`/`futimens` calls) stay the kernel's. The period and the expiries
are measured on that real (wall) clock, so setting the system clock forward
brings the next periodic sync point early and setting it back delays it.

dcfs serves requests one at a time in its blocking session loop
(`SessionLoop`, `dcfs/session_loop.h`: libfuse's loop plus the interrupt
drain), which wakes for a message, for the sync timer, and goes on by itself
while a point has steps left (`SessionLoop::WorkIsLeft`). An idle daemon keeps
the cache commits of reads unsynced until its next request or its shutdown,
and on ext4 the rows that wait for a proof. That is safe; it only makes the
re-read after a crash larger.
(libfuse 3.18.2 has no `SYNCFS` handler, and the kernel sends `SYNCFS` only
where `fc->sync_fs` is set (`fs/fuse/inode.c:fuse_sync_fs`, Linux v7.3-rc7): on
fuseblk mounts (`fs/fuse/inode.c:fuse_fill_super_common`, since d3906d8f3cee in
v6.18) and virtiofs (`fs/fuse/virtio_fs.c:virtio_fs_get_tree`), not on a
`/dev/fuse` mount like dcfs's.) A caller's `syncfs(2)` of a dcfs mount
therefore returns 0 and makes nothing on the backing durable, and so would a
read-only remount of it, but that the helper asks the daemon for a sync point
after it (*A read-only remount syncs*, under the mount helper;
docs/limitations.md;
row F1643): `sync_filesystem` (`fs/sync.c`, Linux v6.12 and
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

**The cache's durable point** (step 25.28b; `MakeCacheDurable`).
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
`fault_power_test` shows, on real disks, a fill older than the period
surviving a cut and one after the sync point lost;
`sqlite_durability_test` judges the crash states around an `FSYNC`'s and a
periodic sync point's durable points.

Between requests there is no such bound (`limitations/durability_idle.cfg`:
a commit, then time passing with no request): an idle daemon's last
commits wait for its next request. What a power loss can take away in that
window is cache rows only, which recovery reads again from the backing.
The one effect a user can see is on inode rows minted then (by lookups and
listings): an NFS client holding a handle to one gets `ESTALE` after the
restart (manual, "Shutdown, crashes and restarts").

The request that finds the periodic sync point due does not wait for it
(row F3061): a `GETATTR` answered from the cache would otherwise wait for a
sleeping disk. It runs after the reply, a step at a time. A request that
arrives meanwhile waits for the step under way (dcfs has one thread), one
object's sync, and cannot be interrupted while it does. An `FSYNC`'s durable
point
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
bedrock's `sqlite.cc`), or the clean shutdown's checkpoint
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
SQLite's checkpoint on close. dcfs ends with exit status 32: a failed
`Status` returned up to and out of `main()` (russ, 2026-12-17: "because
the runtime state of the program isn't corrupt (e.g. we're still the
right user) we can do this by returning all the way up to and from
main(). So no _Exit or exit() call. Only a chain of failed Status."). The
mount stays, dead, so no program writes to the directory below it.

The cache stays as it is, and dcfs starts no other in its place (russ,
2026-12-28: "Don't do this. Just do an orderly emergency shutdown (leave a
dangling mount so no writes go to the backing) and leave it for the
administrator to fix."). Until then dcfs renamed it aside, and the next start
made a fresh one. What the administrator can do follows from what is left:

- *On the same boot* the cache cannot be used. The kernel may go on showing
  commits that the disk never got, and no later fsync tells. If they do go, a
  program that reads or writes a file through the dead mount is one that no row
  of the cache knows. So the stop records the failure in a file in `/run/dcfs`
  (`dcfs/cache_failure.h`), named by a hash of the database's canonical path,
  as soon as the loop has ended and again if the stop's own fsync fails. A
  start that finds the record refuses, before SQLite opens the database, and
  so does `fsck.dcfs`, which does not delete it either. The record is in `/run`
  since the disk that failed may refuse it, and since it is to go with the
  boot.
- *After a reboot* the record is gone, and so are the programs. The cache is
  what a power loss at the failure leaves: recovery stops at the gap, which
  lies after the last durable point that succeeded, and nothing after the
  failure was promised durable. The start recovers it like any other. If the
  disk still fails, dcfs stops again.
- *Without the cache*: the administrator unmounts and deletes the database. The
  next start finds an empty one with a record, and takes it, and removes the
  record, once no mount of the old one lives. The record names their
  connections (`held_mounts`), as the rows went with the old database. The
  fresh one syncs the backing before it caches anything, as every fresh
  database does: the dirty marks of the backing's changes went with the old one
  (`cache_state.sync_owed`; `formal/durability.tla`'s `UnsyncedIsDirty`).

A dcfs that is killed between the failure and the record, or that cannot write
to `/run`, leaves none (the second is logged at ERROR, with what to do). So
whoever opens the cache first writes the bytes of its log over the log and syncs
it (`OpenCacheDatabase`), which puts on the disk what it will read; if that
fails, the start is refused, and may be tried again. That touches the disk of
the cache alone. On btrfs, which writes a copy, it needs as much free room there
as the log has, about 4 MB: with less, a start says so and is refused.
`formal/durability.tla` models all this (`poisoned`, `DeleteAndRestart`,
`PowerLossAndRestart`): `BoundAtRequestEnd`,
`LostOnlySinceSync` and `FsyncedDurable` hold with no exception for
failures, `known_bugs/durability_poisoned_run_goes_on` shows the run
that served on violating the bound, and
`known_bugs/durability_failure_not_recorded` the start on the same boot.
`test/qemu/guest/poison_cache_test.cc`
fails the WAL's fsync under the daemon.
