# The sync timer: design

Row F3061. Product, 2026-12-23, for russ to read before any code.

## What it fixes

Today the backing is synced by the first request after a change is old
enough. After a change and a long quiet, that request may be one the cache
answers, and the sync wakes a sleeping disk for it. With the timer the sync
happens by itself, soon after the kernel's own writeback, while the disk is
normally still awake. No request syncs the backing any more, except a
program's own `fsync` or sync.

## The rule for safety

A row leaves the dirty set only after a sync step succeeded that makes
durable everything the row stands for. Time never clears a row. If the timer
fires early, late or never, dcfs is still correct: early costs a write sooner
than the kernel's, late costs a possible spin-up, never costs a longer
recovery after a crash. The model must hold with the timer free to fire at
any moment.

## When it fires

- Armed by a change made in this run, if it is not armed already; for a file
  open for writing, by its last writer's close. Nothing dirty: nothing armed,
  and the daemon does not wake.
- Rows carried over a restart, or recovered after a crash, do not arm it. The
  next change's sync clears them too. So a restart alone never wakes a disk
  (russ, 2026-12-22: "we're allowed to have dirty sets that live
  indefinitely").
- Due when that change's age is the kernel's expiry (30 s by default), plus the
  flusher's period (5 s), plus 10 s: 45 s by default, on every filesystem.
  With the defaults any wait from 35 s to 57.5 s finds the disk awake, whatever
  the filesystem's commit interval (`formal/writeback_clock.tla`), so dcfs need
  not read that interval. A row whose only change is an access time on a
  `lazytime` mount waits for the kernel's 12-hour expiry instead, as today.
- If the kernel is late, the sync does the rest of the writing itself. That
  is safe, and the disk is busy anyway.
- Step 1's `syncfs` covers younger rows too, as today's does. Step 2 leaves
  rows younger than the expiry and one flusher's period (the expiry alone would
  be sooner than the kernel), and sets the timer again for the oldest of them.
- Rows no sync can clear (a file open for writing, or kept for a dead mount)
  arm nothing.
- A failed sync does not arm it again: no retry loop. The rows stay. After a
  failure only a change made since then arms it, at that change's own age, so
  a failing disk is tried at most once a wait and only after a new change. The
  attempt covers the old rows too. (Counting the old rows' age would fire at
  every change: Main's finding, 2026-12-23.) A program's own sync that
  succeeds clears them as well.
- `vm.dirty_writeback_centisecs = 0`: no timer (russ, 2026-12-18: "No
  periodic sync"). The rows stay dirty until a program syncs.
- The clock is `CLOCK_MONOTONIC`, which stands still in suspend, as the
  kernel's own ages do.

## What it does when it fires

If nothing is dirty: nothing, no I/O (russ, 2026-12-02).

It lands in two steps. **Step 2 is done first** (russ, 2026-12-23: "I'd
actually do the fsync change first though"; "the syncfs call may have other
semantics than what we care about (such as spinning up the disk)"). Until the
timer is there, the `fsync`s run where the `syncfs` runs today, at a request
once the rows are old enough.

**Step 1: the timer, with today's `syncfs`.** Only the trigger changes. What
is synced and what is cleared stay exactly as they are, so none of the open
questions below arise. This removes the spin-up.

**Step 2: `fsync` instead of `syncfs`.** This stops dcfs from writing back
other programs' files, as russ decided on 2026-10-18 and 2026-11-30.

Which calls, from [the kernel's source](fsync-without-spinups-2026-12-23.md)
(v6.12, v6.18, v7.3-rc7; each fact still needs its test):

| Backing | Sync step | When rows are cleared | I/O when the kernel is done |
|---|---|---|---|
| generic: any other filesystem, and ext4 without a journal | `fsync` of each due directory and of each due file (russ, 2026-12-23: "For syncing, I think we can still do fsync"); a warning at the start that a failure the filesystem does not report cannot be seen | when both succeed | unknown |
| ext4 | for each written file, `sync_file_range` with both waits; then one `fsync` of the root directory, a full journal commit that covers every change so far | when dcfs's next change that must start a journal handle succeeds (create, mkdir, link, unlink, rename, setxattr, a truncate that changes the size): an aborted journal refuses those | none at 1, 100 and 10,000 files, new or only chmodded, their inodes in memory or not (measured on 6.18); `syncfs` sends 1 empty flush there. See the two limits below |
| xfs | as generic, then `statx` of the root as the shutdown signal | when both succeed | none for a directory or the `statx`; one empty flush for a file: 10,000 files, new or only chmodded, are 10,000 flushes, 0 reads, 0 sectors, 0 FUA (measured on 6.18), and 316 reads once their inodes have left memory |
| btrfs | `sync_file_range` of each written file; `BTRFS_IOC_START_SYNC` and `BTRFS_IOC_WAIT_SYNC`, one commit; `fsync` of each written file; `BTRFS_IOC_START_SYNC` again; a file that only changed gets no `fsync` | every row that nothing has changed since the commit, once the last `START_SYNC` has returned 0; see below why one is not enough | none, after the kernel's own writeback too (measured on 6.18); dropped inodes are read |

- A row stands for metadata only: names, and a file's size, blocks, times,
  owner, mode and xattrs. dcfs caches no contents, so clearing a row says
  nothing about data: bytes overwritten in place may still sit in the drive's
  own cache then, as on the backing without dcfs, and a program that needs them
  safe calls `fsync`, which dcfs passes on. `sync_file_range` is there for the
  metadata: a growing file's new size and blocks enter a transaction only once
  its data is written back.
- On xfs a later directory's `fsync` does not cover a written file: the file's
  size is logged only at its writeback, which may come after that directory
  was logged and synced (`xfs_dir_fsync` forces the log only up to the
  directory's own last change; Main's finding, 2026-12-23). For a chmod it
  would, but one rule for every file is simpler: its own `fsync`.
- On btrfs only a `START_SYNC` begun after everything else tells whether the
  filesystem had failed (`fs/btrfs/transaction.c`, v6.12, v6.18, v7.3-rc7). An
  `fsync` fails there once at most and then returns 0. A `START_SYNC` that
  finds the last transaction committing returns 0 if that commit fails and
  leaves the list before `btrfs_wait_for_commit` looks for it, and
  `WAIT_SYNC` then does too. `statvfs` shows a failed commit but not a
  shutdown, by the ioctl or a lost device (`btrfs_force_shutdown`, v7.3-rc7;
  not in v6.18). A failure stays until the next mount, so the last
  `START_SYNC`'s 0 covers all that came before it.
- An error of `sync_file_range` counts as its file's failed `fsync`: it uses up
  the descriptor's error (`fs/sync.c:sync_file_range`,
  `file_fdatawait_range`), so an `fsync` after it returns 0.
- On btrfs `sync_file_range` is not enough: a file's writeback ends before its
  new size joins a transaction (`end_bbio_data_write` only queues that work,
  `fs/btrfs/extent_io.c`, v6.18). Its `fsync` waits for it. After the commit
  the `fsync` costs nothing if the commit had the size: `btrfs_sync_file`
  collects the file's ordered extents before it waits for its pages, and logs
  nothing if there is none and the file's last transaction is committed
  (`skip_inode_logging`; an ordered extent still pending forbids that;
  `fs/btrfs/file.c`, the same in v6.12, v6.18 and v7.3-rc7). Only the cost
  rests on this. The other order, the `fsync`s first, is right too and costs a
  log write and a flush for each file.
- Requests are served between the commit and the last `START_SYNC`. An object
  that changes then keeps its row, for the next point.
- On a `lazytime` mount, times that change alone stay in memory, and neither
  `sync_file_range` nor another object's `fsync` writes them. There a written
  file, and an access-time row, needs the file's own `fsync` (one flush on ext4
  and xfs) or keeps its row.
- A file whose stores dcfs may not see (mapped, or left by a dead mount) counts
  as a written file in every row it gets. With that rule the model finds all
  the schemes sound (row F3025).
- The signal of a failed filesystem is read after the `fsync`, never before:
  the failure can come in between.
- xfs's signal is a `statx` of the root: `EIO` once it has shut down
  (`fs/xfs/xfs_iops.c:xfs_vn_getattr`, v6.12, v6.18, v7.3-rc7). It reads the
  inode in memory alone, where a `getxattr` may read an attribute block, and
  needs no capability. A limitation: xfs sets the log's flag before the mount's,
  and `statx` tests the mount's (`fs/xfs/xfs_log.c:xlog_force_shutdown`). A
  point whose `fsync` and `statx` both fall between those two statements, on a
  disk whose log write has just failed, clears a row that is not durable
  (`formal/limitations/writeback_flags_apart.cfg`). Not mended: only a `syncfs`
  would tell, which writes other programs' files.
- How "none" was measured on ext4 and btrfs: one mount a cell with `commit=1`
  kept through the counted window, so that no remount could sync first; three
  identical runs a cell (Main, row F2014).
- Two limits of ext4's "none". Dropped inodes cost no read because the
  inode table's buffers stay in memory until jbd2 checkpoints them, which a
  journal under pressure need not wait with (from the source, not measured).
  And it holds only with no transaction running: another program's changes
  make the root's `fsync` commit theirs, one commit for all. Right after
  10,000 new files the step is 1 commit, 1 flush, 1 FUA and 85,608 sectors
  (`syncfs`: 91,184).
- On ext4 a chmod, a chown to the same owner, a time change, a truncate to the
  same size and a plain write prove nothing: `ext4_dirty_inode` ignores the
  refused handle. The first chmod after the abort even returns 0.
- So the test write is not needed, nor an attribute of dcfs's on the root.
- A program's own sync (`DCFS_IOC_SYNC`) proves no more on ext4 than the root's
  `fsync` does. There dcfs makes the proof at once, by a change that needs the
  journal and changes nothing: the removal of an xattr the root does not have.
  An aborted journal refuses it (`EROFS`); a working one answers `ENODATA`. It
  opens a transaction whose commit writes two blocks of the journal, so only
  a sync that a program asked for, or that a fresh database owes, does it: the
  disk is awake (`kernel_facts_ext4_fsync_test`).
- A rename between two names of one inode proves nothing either: the VFS answers
  it itself (`fs/namei.c:vfs_rename`).
- Some objects cannot be synced: a symlink, a FIFO, a socket, a device node.
  Their creation is covered by their directory's `fsync`. A later change of
  one, on generic and xfs, keeps its row until a program's own sync: one
  re-read after a crash, and rare.
- Clearing on a directory's `fsync` alone rests on one premise: a name made
  durable brings its object, no older than its creation.
- A file whose own `fsync` failed (its data could not be written) keeps its
  row until a start on another boot recovers it: the kernel tells of it once,
  and the next `fsync` returns 0 although the size never reached the disk.
  (Another mount of SOURCE in the same boot may show the same superblock,
  which another mount of the device kept.) The mark is in the
  database, since a stop and a start on the same boot carry the row, and it
  drives no point. A program's own `fsync` that fails makes the same mark. A
  start after the daemon died takes every written row for a failed one: the
  daemon may have died between the error and the mark. (Not on ext4, which
  logs a size before it writes the data.)
- So a program's own sync (`DCFS_IOC_SYNC`, one `syncfs`) does not clear a
  written file's row on generic, xfs and btrfs: it does not say whose data
  could not be written. The file's own `fsync` does, unless a failed `syncfs`
  has used the error up (Linux 6.12 with ext4: in 3 runs of 10 no `fsync` told
  of it after). So a failed one marks every written file, and one that a
  mapping may still store to even if it has no row then.
- Left open: a program's `msync` of a mapping, or its `O_SYNC` write through a
  passthrough descriptor, reaches the backing file with no
  request of dcfs's (`fs/backing-file.c:backing_file_mmap`, v6.18). If it is
  told of the error first, a descriptor dcfs opens later hears nothing
  (`lib/errseq.c:errseq_sample`), and the row goes. A real descriptor opened
  before the write, in place of the `O_PATH` one a written file holds, would
  still be told. It costs one more open for each open for writing and a
  second descriptor while the file is open; it does not stop an `execve`
  (it is read-only) nor a freeze, but it makes every other program's write
  lease on the file fail for as long as it is held
  (`fs/locks.c:check_conflicting_open`), and the stop's own lease must then be
  taken on it. Not built: a limitation
  (`formal/limitations/writeback_error_taken.cfg`).
- The root's descriptor must be a real one, kept open: `O_PATH` cannot be
  synced, and an inode dropped from memory costs reads.
- A failed write of a block to its final place, after its commit, is seen by
  no `fsync`. `syncfs` reports it once and then forgets it, so today's code
  does not hold on to it either.

On ext4 and btrfs the number of calls depends only on the files written, not
on all that changed. Where many calls remain, the daemon does one at a time
and serves waiting requests between them.

## One object at a time

A sync point is a list of objects. For each, dcfs `fsync`s it and clears its
row, with nothing of dcfs's between, then serves the requests that wait, then
goes on. So no snapshot of the dirty set has to outlive one object, but on
ext4, where it lives until the proof, and for btrfs's commit. (`left` in
`formal/writeback.tla`; arm `"each"` in `formal/dcfs_sync.tla`.)

The dirty table says what a row needs, a later value covering the earlier:

| Value | Set by | What clears the row on generic and xfs |
|---|---|---|
| created | the create | the `fsync` of the directory that holds the object now |
| changed | any later change of it, a rename and a link too | its own `fsync`, once its names are durable |
| written | an open for writing, and any row made while stores may come unseen | the same |
| failed | its `fsync` failed | nothing in this boot |

- The directories go first, so that one point clears a new file too, and each
  after the directory above it: an `fsync` of a directory does not make its
  own name durable either.
- A name is durable if its directory had no row at some moment of the point
  since the object last changed. What comes into a directory after its
  `fsync` keeps none of the older ones waiting.
- An object whose `fsync` or open fails keeps its row and the point goes on:
  only the whole filesystem's stop ends it.
- A directory's `fsync` covers the `created` rows of the objects it holds now,
  by the cache's own names; they go together, after the directories. A file
  created in D and renamed to E is `changed`, so neither directory's `fsync`
  clears it alone; a hard link makes its file `changed` too.
- An object the cache has no name for (its directory was recovered, or its
  name could not be read again) waits until no directory is dirty, and needs
  its own `fsync`, a created one too: dcfs cannot say which directory's
  brings it. The rule is applied at the sync, not at the recovery, since a
  name can become unknown without one.
- The object whose row went, and it alone, leaves the set of rows known to be
  durable. The others stay in it, or each later change would pay an `fsync` of
  the cache.
- That set must know which value is durable: a chmod right after a create
  takes the fast path, and would else leave the row `created`.

## Settled by the model, and what is left

`formal/writeback.tla` (every phase, no clock) and `formal/writeback_clock.tla`
(the wait) hold for the table above. Settled there: files written through
`mmap` and the writers of a dead mount (row F3025); that a file needs its own
`fsync` on generic and xfs; that no sticky failure record is needed for
metadata on ext4, xfs and btrfs.

Left before the code lands:

1. **Many files** (row F2014): the cost of 10,000 `fsync`s on xfs and generic.
2. **The kernel's facts** the schemes rest on, each with its guest test.

## How old a row is

A sync point leaves alone what the kernel should not have written yet. The
dirty table's clock (`seq`) orders the rows; dcfs keeps, in memory, pairs of a
time and that clock (`dcfs/dirty_ages.h`), at most eleven, and a row is old
enough if its `seq` is no larger than that of a pair older than the expiry and
one flusher's period.

- The age counts from when the row was made, not from the last change. So does
  the kernel's: `fs/fs-writeback.c:__mark_inode_dirty` sets `dirtied_when` only
  of an inode that is not on a dirty list yet, and `redirty_tail_locked` moves
  it only to keep the list in order (v6.18).
- It decides which `fsync`s are tried when, never what may be cleared, so a
  clock that is set moves a sync and no more.
- After a start every row counts from the start, so no start syncs at once.
- With `vm.dirty_expire_centisecs` and the period at 0 every row is old enough
  at once.

## The disk's spin-down time

russ, 2026-12-23: "we should assume some minimum spin-down timer. Let's say 60
seconds". So a disk sleeps no sooner than 60 s after its last I/O. Only
spin-ups rest on this, never safety.

- The timer must fire less than 60 s after the change: the kernel may have
  written and committed it at once (the high-water mark), and then the disk may
  sleep 60 s later. 45 s is well inside.
- Fired in time, a file's flush finds the disk awake and costs no spin-up.
- With an expiry raised above about 50 s no wait is safe for a point that
  always sends I/O: it may wake the disk after an early write by the kernel.

## The kernel's side in the model

russ, 2026-12-23: "Make sure the formal model properly covers the behavior for
all possible phases of the two timers of dcfs's and the kernel's writeback.
Also make sure that the kernel's high-water mark early-writeback is covered
too."

- The kernel is its own actor, with no clock: it may write back any one dirty
  object at any moment, whatever its age, and commit at any moment, and either
  may fail. Past the high-water mark it does exactly that: every dirty file is
  eligible, and it stops as soon as it is under the mark
  (`fs/fs-writeback.c:wb_writeback`, `for_background`, Linux v6.18).
- These steps may fall between any two steps of a sync point or of a change.
  Each `fsync` is a step of its own.
- A second, clocked model has both timers and the 60 s spin-down at every
  relative phase, for what only time decides: syncing too early, and finding
  the disk asleep.
- Each phase that matters gets a check that the model reaches it.
- The disk is an actor too (russ, the same day: "the model in covering those
  should reason about disk spinups"): it may fall asleep whenever it is idle,
  and every I/O that wakes it is counted with its cause. The baseline is what
  the kernel's own writeback costs with no dcfs; the property is that dcfs's
  sync, coming after it, adds no spin-up. Where that fails, the counterexample
  names the cause.

## Tests

- Model first: the timer as a step that may happen at any moment; the present
  safety properties; and the spin-up count of "change, quiet, cached read",
  which is 1 today and must be 0.
- Unit tests on a simulated clock: when it is armed, left alone, set again.
- A time-travel guest, whose clock we own: the writes when it fires, and none
  when nothing is dirty; one case each for dcfs's sync before, during and after
  the kernel's writeback, and after an early one past the high-water mark.
- The spin-up measurement of 2026-12-01 repeated: ext4, xfs and btrfs with 10-
  and 20-minute spin-down.

## Found while planning the timer's model

By reading, 2026-12-23; the timer job starts from these. None is about
safety.

1. One due time per kind of row, the timer set to the earlier. With one, an
   access-time row's 12-hour wait would hide a new file's.
2. A sync that succeeds, whoever asked for it, disarms the timer. Left armed,
   it would sync the next change too early.
3. An access-time row waits 12 hours only if the backing is mounted
   `lazytime`, which dcfs does not read today; elsewhere it waits as a change
   does. Otherwise the timer would wake a sleeping disk by itself.
4. When the kernel's settings change, set the timer again; check the due time
   again when it fires.
5. With requests that overlap (coroutines, later): arm at a mutation's end, or
   one in flight across a firing is never synced.
6. A file held open for writing drives a sync every 30 s today. With the
   timer it drives none until its last writer closes it.
7. The ages need `CLOCK_MONOTONIC`; `ctx.clock` is the wall clock.
8. `MaybeSyncNow` also runs `SweepPins`, which stays with the requests.
9. `dcfs_sync.tla` needs no change for the timer: its periodic point may
   already start at any moment. `durability.tla` and `spinup.tla` do.
