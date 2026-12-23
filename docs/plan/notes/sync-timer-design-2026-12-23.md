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
- Due when that change's age is: the kernel's expiry (30 s by default), plus the
  flusher's period (5 s), plus the backing's own commit interval (ext4
  `commit=`, 5 s by default; btrfs `commit=`, 30 s; xfs's log worker, 30 s),
  plus a small margin. A row whose only change is an access time on a
  `lazytime` mount waits for the kernel's 12-hour expiry instead, as today.
- If the kernel is late, the sync does the rest of the writing itself. That
  is safe, and the disk is busy anyway.
- Step 1's `syncfs` covers younger rows too, as today's does. Step 2 leaves
  rows younger than the kernel's expiry, and sets the timer again for the
  oldest of them.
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
| ext4 | for each written file, `sync_file_range` with both waits; then one `fsync` of the root directory, a full journal commit that covers every change so far | when dcfs's next change that must start a journal handle succeeds (create, mkdir, link, unlink, rename, setxattr, a truncate that changes the size): an aborted journal refuses those | none |
| xfs | `fsync` of each due directory and of each due file; `getxattr` as the shutdown signal, read after them | when both succeed | none for a directory; one flush for a file |
| btrfs | `fsync` of each written file, then `BTRFS_IOC_START_SYNC` and `BTRFS_IOC_WAIT_SYNC` | when both succeed; `START_SYNC` fails on a stopped filesystem | none |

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
- On btrfs `sync_file_range` is not enough: a file's writeback ends before its
  new size joins a transaction (`end_bbio_data_write` only queues that work,
  `fs/btrfs/extent_io.c`, v6.18). Its `fsync` waits for it.
- On a `lazytime` mount, times that change alone stay in memory, and neither
  `sync_file_range` nor another object's `fsync` writes them. There a written
  file, and an access-time row, needs the file's own `fsync` (one flush on ext4
  and xfs) or keeps its row.
- A file whose stores dcfs may not see (mapped, or left by a dead mount) counts
  as a written file in every row it gets. With that rule the model finds all
  the schemes sound (row F3025).
- The signal of a failed filesystem is read after the `fsync`, never before:
  the failure can come in between.
- On ext4 a chmod, a chown to the same owner, a time change, a truncate to the
  same size and a plain write prove nothing: `ext4_dirty_inode` ignores the
  refused handle. The first chmod after the abort even returns 0.
- So the test write is not needed, nor an attribute of dcfs's on the root.
- ext4 without a journal has no such proof: decide in the model (a flush, or
  today's `syncfs`).
- The root's descriptor must be a real one, kept open: `O_PATH` cannot be
  synced, and an inode dropped from memory costs reads.
- A failed write of a block to its final place, after its commit, is seen by
  no `fsync`. `syncfs` reports it once and then forgets it, so today's code
  does not hold on to it either.

On ext4 and btrfs the number of calls depends only on the files written, not
on all that changed. Where many calls remain, the daemon does one at a time
and serves waiting requests between them.

## Open, to be settled in the model before step 2

1. **Files written through `mmap`** and
2. **writers left by a dead mount** (row F3025): settled in the present model,
   by the rule above that they count as written. To be shown again in the new
   one, with every phase of the kernel's writeback.
3. **Do files need their own `fsync`?** One old note says directories only,
   another says every object. `fsync(2)` promises a file's data and attributes
   only for that file, so: yes, unless the model and a measurement show less
   is enough.
4. **Many files.** One flush each on ext4 and xfs. `sync_point_cost_test`
   already counts 1, 100 and 10,000 directories right after the change (btrfs
   at 10,000: 10,000 log syncs for an `fsync` each, against one commit and one
   preflush). Missing: files, and both after the kernel's writeback. To be
   counted before step 2 is chosen over keeping `syncfs` there.
5. **The sticky failure record** (24.8) belongs to step 2. With the proof on
   ext4, see first what of it is still needed.

6. **xfs: one flush for each changed file.** With the timer the disk is awake
   for it. Counted by row F2014.

## The disk's spin-down time

russ, 2026-12-23: "we should assume some minimum spin-down timer. Let's say 60
seconds". So a disk sleeps no sooner than 60 s after its last I/O. Only
spin-ups rest on this, never safety.

- The timer must fire less than 60 s after the change. The kernel may have
  written and committed the change at once (the high-water mark), and then the
  disk may sleep 60 s later.
- The sum above gives about 45 s on ext4, but 70 s on xfs and btrfs: too late.
  It is capped below 60 s there. dcfs may then commit a little before the
  filesystem would have, on a disk its own write at 30 to 35 s keeps awake.
- Fired in time, a file's flush and ext4's test write find the disk awake and
  cost no spin-up. The scheme that clears rows at the next change is then
  needed only for syncs run at a request, before the timer exists.
- An expiry raised by the administrator can break the bound after an early
  write.

By hand; the clocked model is to confirm or refute it.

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
- Today's model is short of this: it takes the kernel's write and commit as one
  step, for a file only, and lets neither fail.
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
