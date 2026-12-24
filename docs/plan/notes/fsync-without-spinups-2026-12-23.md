# fsync without spin-ups: what the kernel lets a sync step skip

Researched by: Claude Sonnet 5.5 (claude-sonnet-5-5), 2026-12-23.

Question (Product session, for russ): the sync timer fires after the
kernel's own writeback has finished, so there is nothing left to write.
Which sync step makes each kind of dirty row durable then, with no I/O of its
own, on ext4, xfs and btrfs? Two costs remain that could wake a sleeping
disk: on ext4 the probe that finds a journal that aborted while idle (a
same-value `trusted.*` setxattr), and on ext4 and xfs the cache flush that an
`fsync` of a regular file sends even when everything is on disk. The
starting point is [24.8](24.8-remembering-a-failed-sync.md) (its measured
tables) and [the sync timer design](sync-timer-design-2026-12-23.md) (lane
112, not on main when this was written); the sync point's arms are in
`formal/dcfs_sync.tla` and `docs/plan/phases/25-style-convergence.md`,
25.28f.

Every kernel claim is cited as tag, file:function. Tags read: v6.12, v6.18,
v7.3-rc7. Where a claim is shown at v6.18 only, the other two were compared
for the named function and agree, unless a line says otherwise. A claim is
marked **source** (read), **inference** (my reasoning from what I read) or
**measured** (taken from 24.8, not re-run). Nothing here was run; no guest
test was written. The last section lists what needs a
[kernel-facts test](/docs/rules/design/undocumented-kernel-behaviour.md).

## Answers in short

- **A. "The next change is the proof" holds on ext4 for the changes whose
  handle start returns its error, and fails for others.** The abort flag is
  always set before a failed commit counts as done (all three tags), and it
  never clears. So a later mkdir, create, link, unlink, rename, symlink,
  mknod, setxattr or size-changing truncate that succeeds proves no commit
  failed before it. A chmod, a chown that changes no id and a utimensat are
  not proofs: `ext4_dirty_inode` ignores a failed handle start
  (`kernel_facts_ext4_fsync_test`,
  `Ext4AbortFactsTest.OnlyThreeKindsOfChangeReturnZeroTheFirstTime`). A
  truncate to the same size and a buffered write are not on the proof list
  either, though on 6.18 that test sees both refused on the first call (the
  write's refusal is not explained; on 6.12 it is EIO): what this kernel does,
  not something to rest on. Four failures stay
  invisible to the proof: a failed checkpoint write, an ignored cache-flush
  error, an ordered-data write error, and a mount with `nobarrier`.
- **B. ext4 has no readable sign of an aborted journal that starts no I/O.**
  `EXT4_IOC_CHECKPOINT` without the dry-run flag reports it but writes.
- **C. xfs and btrfs latch at once and have a free signal** (xfs `getxattr`,
  btrfs `statvfs` or `BTRFS_IOC_START_SYNC`). An idle xfs directory `fsync`
  returns 0 with no I/O and its guarantee is real when the log write
  succeeded; it also returns 0 when it failed.
- **D. Directories: ext4's directory `fsync` and btrfs's commit cover every
  row kind once the kernel has written the data, with no I/O. xfs has no
  such step**: a file row needs `fsync` of the file, which sends one cache
  flush even when idle.
- **E. A dropped inode costs reads** (ext4: the inode block; xfs: more). A
  directory descriptor kept open avoids them. `O_PATH` cannot be fsynced.
  One fsync of the root stands for all only on ext4.
- **F. The block layer skips the flush only for a device with no volatile
  write cache.** Whether an empty flush wakes a standby disk is not in the
  kernel or in the ATA text I could read; it needs a hardware test.

## A. ext4: "the next change is the proof"

### What every successful path must pass

A handle is started by `__ext4_journal_start_sb`
(fs/ext4/ext4_jbd2.c, v6.12, v6.18). It first calls
`ext4_journal_check_start`, which returns the emergency state, then
`-EROFS` if `is_journal_aborted`, after calling `ext4_abort`. `ext4_abort`
(fs/ext4/ext4.h macro, `__ext4_error` with `force_ro`) calls
`ext4_handle_error`, which sets `EXT4_FLAGS_EMERGENCY_RO` (v6.18; in v6.12
`EXT4_FLAGS_SHUTDOWN`) unless `errors=continue`. `start_this_handle`
(fs/jbd2/transaction.c) checks `is_journal_aborted` again under
`j_state_lock`. **source**

So the first handle start after an idle abort fails with `-EROFS` and from
then on the emergency state is set (except with `errors=continue`, where
`jbd2`'s own flag keeps every later handle start failing). The flag never
clears while mounted: it is cleared only in `jbd2_journal_load`
(fs/jbd2/journal.c). **source**

### Which syscalls start a handle on every successful path

Read in fs/ext4 at v6.18. Starts a handle and returns its error:

| Call | Where | Error returned |
|---|---|---|
| create, mknod, mkdir, symlink, tmpfile | `__ext4_new_inode` (ialloc.c), via `ext4_new_inode_start_handle` | yes |
| unlink, rmdir | `__ext4_unlink`, `ext4_rmdir` (namei.c) | yes |
| link | `__ext4_link` (namei.c) | yes |
| rename | `ext4_rename`, `ext4_cross_rename` (namei.c) | yes |
| setxattr, removexattr, also with an unchanged value | `ext4_xattr_set` (xattr.c): the handle starts before the values are compared | yes |
| truncate or setattr with a new size | `ext4_setattr` (inode.c), `ext4_journal_start(EXT4_HT_INODE)` | yes |
| truncate to the same size | `ext4_truncate` (inode.c) starts a handle | yes |
| chown that changes an id | `ext4_setattr`, `EXT4_HT_QUOTA` handle | yes |

Does not prove anything:

- **chmod, chown that changes no id, utimensat, and the mtime update of a
  write** end in `mark_inode_dirty`, which calls `ext4_dirty_inode`
  (fs/ext4/inode.c; `__mark_inode_dirty`, fs/fs-writeback.c). That function
  starts a handle and **returns without an error if the start fails**
  (identical at v6.12, v6.18 and v7.3-rc7). `ext4_setattr` tests only the
  emergency state at its top. So on an idle-aborted journal the first chmod
  returns 0, and the abort is detected and latched as a side effect; the
  second chmod gets `-EROFS`. **Corrected:** with `errors=continue` the
  second chmod gets EROFS too on 6.18, and every kind answers as under
  `errors=remount-ro` (`Ext4AbortFactsTest.OnlyThreeKindsOfChangeReturnZeroTheFirstTime`,
  both options); the second answer is EIO before Linux 6.15 (the shutdown
  flag), EROFS from it (the same test on 6.12 and 6.18).
  **source**; the 24.8 table's "a mutation anywhere: EROFS" was measured
  with a create, not with these.
- **A buffered (delalloc) write**: `ext4_file_write_iter` (fs/ext4/file.c)
  tests only `ext4_emergency_state`, which is not yet set. `ext4_da_write_begin`
  starts no handle. **source**. **Corrected:** on 6.18 the first buffered
  write, in place or appending, fails with EROFS (EIO on 6.12), as does a
  truncate to the same size (`ext4_setattr` calls `ext4_truncate` even if the
  size is unchanged, fs/ext4/inode.c), both in
  `Ext4AbortFactsTest.OnlyThreeKindsOfChangeReturnZeroTheFirstTime`. The
  write's refusal is not explained (a lazytime mount did not change it in a
  trial run), so neither joins the proof list.
- **lazytime**: a time-only dirtying does not call `dirty_inode`
  (`__mark_inode_dirty`, the comment before the call). **source**
- `vfs_fsync_range` (fs/sync.c) calls `mark_inode_dirty_sync` for a plain
  `fsync` when the inode has `I_DIRTY_TIME`. That starts a handle through
  `ext4_dirty_inode`, so such an fsync can open a transaction (a write)
  and still not report a failed start. `fdatasync` does not. **source**

**Verdict:** T2 must be one of the first table's calls. dcfs makes those
only when a client asked for them; it must not make one up for the purpose
(a made-up one costs a transaction, see "Does a probe cost the dirtying or
the handle" below).

### Is the abort flag set before the commit counts as done?

In `jbd2_journal_commit_transaction` (fs/jbd2/commit.c), every failure path
calls `jbd2_journal_abort` before
`WRITE_ONCE(journal->j_commit_sequence, ...)`, which stands near the end of
the function. v6.18: the aborts are at
the data-submit, descriptor, block-mapping, log-buffer wait, commit-record
submit and commit-record wait steps; the sequence write follows them all.
v6.12 and v7.3-rc7 have the same order (sequence write after the last
abort). `jbd2_journal_abort` sets `JBD2_ABORT` under `j_state_lock` (write
lock) in fs/jbd2/journal.c. The sequence write is in a later write-locked
section, and `start_this_handle` and `jbd2_log_wait_commit` take the read
lock. So there is no window in which a waiter sees the commit done while a
later handle start does not see the abort. **source**

A directory `fsync` that waits sees the failure: `jbd2_log_wait_commit`
returns `-EIO` if the journal aborted. One that finds nothing running or
committing does not wait and does not look:
`__jbd2_journal_force_commit` returns 0 for "nothing to commit"
(fs/jbd2/journal.c), `jbd2_complete_transaction` likewise for a stale tid.
That is 24.8's "0, 0". **source**

### Is a failed commit always an abort?

No. Four exceptions, all in fs/jbd2/commit.c unless stated:

1. **Ordered-data write errors.** `journal_finish_inode_data_buffers`
   errors are logged ("Detected IO errors while flushing file data") and
   cleared (`err = 0`) at v6.18 and v7.3-rc7. At v6.12 the journal aborts
   only if `JBD2_ABORT_ON_SYNCDATA_ERR` is set, which is `data_err=abort`.
   With `data_err=abort`, ext4 aborts the journal later, from the I/O end
   work (`ext4_end_io_end`, fs/ext4/page-io.c, v6.18), possibly after the
   commit that carried the metadata. A data error is not a metadata
   failure, so the commit is still correct. The row kind that matters is
   (3) below. **source**
2. **Ignored flush errors.** The return of `blkdev_issue_flush` is dropped
   at the external-journal flush of the fs device before the commit record,
   at the `journal_async_commit` flush after it, and in
   `jbd2_cleanup_journal_tail`. With `journal_async_commit` the commit
   record is not a `PREFLUSH | FUA` write
   (`journal_submit_commit_record`), so a failed flush is invisible.
   **source**. A failed flush that is part of the commit record's own
   `PREFLUSH | FUA` bio fails that bio, so `journal_wait_on_commit_record`
   returns `-EIO` and the journal aborts (**inference**: the flush failure
   is reported through the bio status; not read in blk-flush.c).
3. **A failed checkpoint write.** Checkpoint is the write of a committed
   block to its home location. In `jbd2_log_do_checkpoint` and
   `jbd2_journal_try_remove_checkpoint` (fs/jbd2/checkpoint.c) a buffer is
   done when `buffer_dirty` is false; a failed write clears dirty and
   `end_buffer_write_sync` only sets the write-error flag and the bdev
   mapping's errseq (`mark_buffer_write_io_error`, fs/buffer.c). Nothing in
   jbd2 reads the flag (no use of `buffer_write_io_error` in fs/jbd2 other
   than the superblock buffer; `CHECKPOINT_IO_ERROR` no longer exists at
   v6.12). So a failed home-location write does not abort the journal and
   no handle start sees it. It is seen by `syncfs` (the errseq), which is
   24.8's "EIO once per block device". **source**. **Corrected** (K4,
   `Ext4AbortFactsTest.AFailedWriteToTheFinalPlaceIsSeenByTheNextChange`):
   the next change that needs the same blocks does see it, as EIO, not
   EROFS and not success (a mkdir after a syncfs whose write of the block
   failed); the filesystem then stops (a syncfs answers what a stopped ext4
   answers on that kernel), the root's fsync still answers 0 throughout, and
   a remount replays the committed change.
   - Is the committed change then lost? Only if the log tail moved past it:
     the tail moves in `jbd2_cleanup_journal_tail`, called when the log is
     short of space, at a commit that frees enough blocks (`update_tail` in
     `jbd2_journal_commit_transaction`), and in `jbd2_journal_flush`. Until
     then the change is still in the log and replay writes it. After an
     abort the tail never moves again (`jbd2_cleanup_journal_tail` returns
     `-EIO` when `is_journal_aborted`), so a change committed before an
     abort stays recoverable. **source**; that a failed write lets the tail
     pass is **inference** from the dirty-only test.
   - The kernel's writeback of the home location happens about 30 s after
     the change (dirty expiry) and the sync timer waits for it. So the
     timer's step runs after a failed checkpoint write would have
     happened. That case (a bad sector under a metadata block; a dead disk
     would fail the journal first) is not covered by the proof.
4. **`nobarrier`.** Without `JBD2_BARRIER` no flush is sent at all
   (`jbd2_trans_will_send_data_barrier` returns 0,
   `ext4_fsync_journal` sets no barrier). Nothing then makes a "0" mean
   durable, with a probe or without. dcfs would read the mount options
   (the `options` file under `/proc/fs/ext4/DEV/` shows them, fs/ext4/sysfs.c).

`errors=continue` and `errors=remount-ro` change only what ext4 does when it
finds an error; they do not change whether jbd2 aborts on a failed commit.
`errors=panic` panics at detection. **source** (`ext4_handle_error`).

### Other cases asked

- **Disk write cache fails after a completed commit with no flush:** the
  commit's `PREFLUSH | FUA` write completed, so the commit is in stable
  storage on a disk that honours flush. A later loss of a cache that held
  only later writes loses only those. A disk that lies is not covered by
  anything.
- **No journal:** no jbd2, no abort and no "idle abort" case.
  `__ext4_journal_start_sb` returns `ext4_get_nojournal` (a counter), so a
  later change proves nothing. A directory `fsync` writes the inode and its
  buffers (`ext4_fsync_nojournal`: `generic_buffers_fsync_noflush` at
  v6.18, `sync_inode_metadata` at v7.3-rc7) and flushes (`needs_barrier`
  when the barrier option is on). An earlier failed write is reported once
  per open file by `file_check_and_advance_wb_err` at the end of
  `ext4_sync_file`. **source**. **Measured**
  (`kernel_facts_ext4_nojournal_test`, over drop_writes power cuts): a
  new file's own fsync keeps its name, inode and data (`ext4_fsync_nojournal`
  also syncs the parent); its directory's fsync alone keeps the name and
  inode but not the data; with neither the name is gone
  (`WhatFsyncOfAFileAndOfItsDirectoryKeepOverACut`). After a failed write the
  first fsync answers EIO and the second 0, and the next change succeeds;
  whether another description's fsync and a syncfs are told as well differs
  from run to run, so only the first is relied on
  (`AFailedWriteIsReportedOncePerDescription`).
- **External journal:** an abort is the same. But a directory `fsync` calls
  `ext4_force_commit` and never sets `needs_barrier` or `t_need_data_flush`
  (`ext4_fsync_journal`: the directory case returns before the barrier
  logic), so the data device is not flushed (commit.c flushes `j_fs_dev`
  only if `t_need_data_flush || update_tail`). Metadata rows are in the
  journal and safe; a row that stands for data (kind 3) is not.
  **source**
- **Fast commit:** a directory `fsync` forces a full commit ("Fastcommit
  does not really support fsync on directories", `ext4_fsync_journal`).
  Not examined beyond that.

### Does a probe cost the dirtying or the handle?

Neither is free: any handle start opens (or joins) the running transaction,
and `kjournald2` commits a running transaction when its commit timer
expires, with no skip for an empty one (fs/jbd2/journal.c `kjournald2`;
`jbd2_journal_commit_transaction` has no empty test; **inference** from
reading). So a setxattr that fails after the handle (`XATTR_REPLACE` of a
missing name) would likely cost the same commit as 24.8's same-value one.
A T2 that the client makes anyway starts that transaction regardless, so the
proof adds nothing to it.

### What the idea costs in clearing

Rows stay dirty until a qualifying change. With no change nothing clears
them. 24.8 and the timer note accept dirty sets that live indefinitely
(russ, 2026-12-22, cited in the timer note). The proof also needs dcfs to
know that T2 was one of the qualifying calls and came after T1's fsync
returned.

## B. A readable sign of an aborted ext4 journal that starts no I/O

None found. Looked at (v6.18 unless noted):

| Place | Result |
|---|---|
| `/sys/fs/ext4/DEV/errors_count`, `first_error_*`, `last_error_*` (fs/ext4/sysfs.c) | read from the on-disk superblock copy, which `save_error_info` and `update_super_work` update only when `ext4_handle_error` runs, i.e. after a handle detected the abort |
| `/sys/fs/ext4/DEV/journal_task` | the jbd2 thread's pid; stays after an abort |
| `/proc/fs/jbd2/DEV-8/info` (`jbd2_seq_info_show`) | transaction statistics only |
| `/proc/fs/ext4/DEV/{options,fc_info,es_shrinker_info,mb_*}` | options (`ro` only if mounted so); nothing on abort |
| `statfs`, `statvfs` | ext4 does not set `SB_RDONLY` on an error (comment in `ext4_handle_error`, v6.18 and v6.12) |
| `statx`, mountinfo | no field |
| `FAN_FS_ERROR` | `fsnotify_sb_error` is called from `__ext4_error` and friends, so only when a handle has detected the abort |
| `EXT4_IOC_CHECKPOINT` (`ext4_ioctl_checkpoint`, fs/ext4/ioctl.c, since v6.8) | dry run returns 0 before any journal call. Without it, `jbd2_journal_flush` returns `-EIO` if aborted. But it blocks all updates, checkpoints, and when the log is not empty sends a flush and one or two superblock writes (`jbd2_cleanup_journal_tail`, `jbd2_mark_journal_empty`, `REQ_FUA`). It costs I/O after every set of changes; idle and already empty, none |
| remount | not examined |
| `ext4_sync_file`, `ext4_sync_fs` | test `ext4_emergency_state` first, which is set only after detection |

The one that costs nothing when the journal is empty, `EXT4_IOC_CHECKPOINT`,
is not a probe after changes: it writes. It also writes the dirty home-location
blocks, which the kernel would have written itself, and so closes the failed
checkpoint hole of A.3 for what it writes. **source**

## C. xfs and btrfs

### xfs

- **The signal.** `xfs_attr_get` (fs/xfs/libxfs/xfs_attr.c) returns `-EIO`
  when `xfs_is_shutdown`, before looking up the name, so any `getxattr` on a
  cached inode works, even of a name that does not exist (v6.18; 24.8
  measured it). So xfs needs no target xattr. Mutations fail too:
  `xfs_file_write_iter` and friends test shutdown (xfs_file.c). **source**
- **The latch is immediate.** `xlog_ioend_work` (fs/xfs/xfs_log.c) calls
  `xlog_force_shutdown(SHUTDOWN_LOG_IO_ERROR)` before
  `xlog_state_done_syncing`, which runs the commit callbacks
  (`xlog_cil_committed`) that unpin inodes. v6.12, v6.18, v7.3-rc7. The
  failed write is always flagged before anything can call the log stable.
  **source**
- **An idle directory fsync.** `xfs_dir_fsync` is `xfs_log_force_inode`
  (fs/xfs/xfs_inode.c): it returns 0 when the inode has no log item or
  `ili_commit_seq` is 0. That field is cleared in `xfs_inode_item_unpin`
  when the last pin goes, "as a fsync/fdatasync operation on the inode at
  this point is a no-op" (fs/xfs/xfs_inode_item.c). The pin is dropped by
  `xlog_cil_committed`, which runs after the commit iclog's I/O completed.
  The commit iclog always carries `XLOG_ICL_NEED_FUA` and the first iclog
  of a checkpoint `NEED_FLUSH` (`xlog_cil_push_work`,
  `xlog_cil_set_ctx_write_state`, fs/xfs/xfs_log_cil.c). So **with the
  write successful, a 0 with no I/O is a real guarantee**: the checkpoint
  and everything before it in the ordered log is on stable storage.
  **source**
- **With the write failed** the same unpin runs (with `abort`) and a
  directory `fsync` also returns 0, because `xfs_dir_fsync` does not test
  shutdown (`xfs_file_fsync` does, for files). That is 24.8's "0, 0"
  (**measured**). It is not "shutdown not yet flagged": the flag is set;
  the fsync does not read it. So the xfs signal must be read separately.
- **A force of a sequence that is not complete** waits for the iclog
  (`xlog_force_lsn`, the `default:` case sets no new flags: "stable when it
  completes"). **source**
- **After the log worker pushed the CIL** (`xfs_log_worker`, then
  `xfs_log_force`): the push wrote its iclog with the flags above, so an
  idle directory `fsync` afterwards returns with no I/O and the flush did
  happen. **source**
- **Does an fsync of ANOTHER inode logged later cover earlier changes?**
  `xfs_log_force_seq` forces the CIL up to that sequence
  (`xlog_cil_force_seq`) and waits for the iclog of that checkpoint; the log
  is ordered and a checkpoint's commit write waits for older iclogs and
  carries a pre-flush, so yes, every earlier change is durable when the
  later one is (**inference** from `xlog_cil_push_work`: the wait on
  `ic_prev` and the `NEED_FLUSH` it sets). But it is the other inode's
  own sequence that is forced; a directory whose own `ili_commit_seq` is 0
  forces nothing.

### btrfs

- **The signal.** A failed transaction commit calls `btrfs_abort_transaction`
  (`cleanup_transaction`, fs/btrfs/transaction.c). `__btrfs_abort_transaction`
  calls `__btrfs_handle_fs_error` (fs/btrfs/messages.c), which stores
  `fs_error` and calls `btrfs_set_sb_rdonly`, all before the commit's waiters
  are released (`cleanup_transaction` runs after it). So the flag is set
  before any wait ends. Readable with no I/O: `statvfs` (`ST_RDONLY`), and
  `BTRFS_IOC_START_SYNC`, whose `start_transaction` returns `-EROFS` when
  `BTRFS_FS_ERROR`. v6.12, v6.18, v7.3-rc7 (the START_SYNC body is the same
  at all three). **source**; 24.8 measured the `statvfs` flag.
- **A commit of an errored fs.** `btrfs_wait_for_commit` for a transid at or
  below the last committed one returns 0 at once without looking at the
  error (fs/btrfs/transaction.c), so `BTRFS_IOC_WAIT_SYNC` alone is no
  signal. `START_SYNC` first is. **source**. **Measured**
  (`kernel_facts_btrfs_fsync_test`,
  `BtrfsAbortFactsTest.StartSyncAndStatvfsSayStoppedWaitSyncDoesNot`):
  START_SYNC fails with EROFS and statvfs shows read-only after a failed
  commit, whoever asked for it (syncfs, START_SYNC or a file's fsync); WAIT_SYNC
  of a committed transid answers 0, and of the failed one EINVAL; and an
  fsync of the idle root answers 0, so the root's fsync is no signal on btrfs.
  A START_SYNC's own waiter is told EIO or EINVAL, which varies from run to
  run on all three kernels. After `FS_IOC_SHUTDOWN` (Linux 7.1 on; ENOTTY on
  6.12 and 6.18, where nothing stops) START_SYNC fails with EROFS and syncfs
  with EROFS but statvfs is **not** read-only, an fsync of an idle file and
  of the root answer 0 and an fsync of a file with a change in the running
  transaction EROFS (`BtrfsAbortFactsTest.AShutDownBtrfsIsNotReadOnlyInStatvfs`):
  after a shutdown the read-only flag is no signal. A failed data write that
  `sync_file_range` reported is not reported again by an fsync of the same
  descriptor, on ext4, xfs and btrfs alike (`data_error_fsync_test`, run on
  ext4: generic code).
- **No running transaction.** `btrfs_ioctl_start_sync` (fs/btrfs/ioctl.c):
  `btrfs_attach_transaction_barrier` returns `-ENOENT` (after
  `btrfs_wait_for_commit(fs_info, 0)`, which finds nothing committing), and
  the ioctl returns the last committed transid ("No running transaction,
  don't bother"). `WAIT_SYNC` of that transid returns 0. **No I/O.** (Only
  `btrfs_orphan_cleanup` runs first: a no-op after its first run per root,
  **inference**.) With a running transaction, START_SYNC starts its commit:
  the commit the kernel would do within `commit=` anyway. 24.8 and the
  timer note say the idle cost of the commit is not measured: see the test
  list.
- **An idle directory fsync**: 24.8 measured no I/O. Not read in source
  here.

## D. Rows that stand for files

Three kinds: (1) a new file's creation, (2) chmod, chown, times, xattr of
an existing file, (3) the size and mtime of buffered writes.

### ext4

`ext4_sync_file` for a directory is `ext4_force_commit`
(`ext4_fsync_journal`): a full journal commit of the running and committing
transactions (`__jbd2_journal_force_commit`), so every journaled change of
any inode on the filesystem is in it. The commit record is `PREFLUSH | FUA`
on a single device, so data blocks that ordered mode wrote earlier are
flushed as well.

- (1) covered. (2) covered: each is a handle's journaled change.
- (3) covered only if the kernel's writeback has run. A delalloc page that
  is still dirty is not allocated, its size is not in the inode on disk
  (`i_disksize` moves at writeback), and a commit does not write it. The
  step cannot tell: add
  `sync_file_range(fd, 0, 0, WAIT_BEFORE | WRITE | WAIT_AFTER)`
  first (fs/sync.c: `file_fdatawait_range`,
  `__filemap_fdatawrite_range`; it never calls `->fsync` and sends no
  flush, and with nothing dirty or under writeback does no I/O; it also
  returns an earlier writeback error). Then the directory fsync commits the
  metadata that writeback journalled. **source** for each part;
  **inference** that the combination leaves nothing out.
- Idle I/O: **none** for the directory (24.8 measured;
  `__jbd2_journal_force_commit` returns 0 when nothing is running or committing).

### Where the flush of an idle file fsync comes from

- **ext4**: `ext4_fsync_journal` sets `needs_barrier` when
  `JBD2_BARRIER && !jbd2_trans_will_send_data_barrier(journal, tid)`. For a
  tid already committed that function returns 0 ("If 0 is returned,
  transaction may or may not have sent the barrier"), so `needs_barrier`
  is true and `ext4_sync_file` calls `blkdev_issue_flush`. Skipped when:
  the barrier is off (`nobarrier`); the transaction is still to commit
  (the commit will send it); the filesystem is read-only; for a file with no
  journal only if `barrier` is off. Not skipped by `fdatasync` or by a
  clean inode. v6.12, v6.18, v7.3-rc7. **source**
- **xfs**: v6.12 and v6.18 `xfs_file_fsync` sends `blkdev_issue_flush`
  after `xfs_fsync_flush_log` when `!log_flushed` (and, v6.12/6.18, for a
  real-time inode or separate log device it flushes earlier and
  unconditionally); v7.3-rc7 sends it whenever `!log_flushed`, to the
  inode's own target. `log_flushed` is set only in `xlog_force_lsn` when
  this call itself forced an active iclog. With nothing to force, it stays
  0. So skipped only when this fsync wrote the log itself. **source**
- Also: `vfs_fsync_range` of a file with `I_DIRTY_TIME` (lazytime) first
  dirties it: an fsync that opens a transaction on ext4. `fdatasync` does
  not (fs/sync.c). **source**

### xfs

No zero-I/O step for a file row exists that I found.

- (1) A new file's creation is one transaction that logs the directory
  entry and the new inode together (**inference**: not read in
  xfs_inode.c here); a directory fsync forces the log to the directory's own
  last sequence, so it covers the creation if the directory's last change
  is that or later. Rows of kind (1) are covered by the directory fsync of
  the parent; idle cost none (`xfs_log_force_inode` returns at `!seq`).
- (2) and (3) need the file's own sequence. `fsync` of the file forces it,
  which when idle (sequence 0) is a no-op log force followed by the flush
  above: **one cache flush, no write**. `fdatasync` is the same.
  An fsync of the parent directory does not cover them.
- No dcfs-callable step forces the whole log without a transaction of its own
  except `syncfs`, which is what is being avoided.

### btrfs

`BTRFS_IOC_START_SYNC` + `WAIT_SYNC` (arm C of the model): no I/O when no
transaction is running (C above). A commit covers (1) and (2): inode items
and their updates join the transaction (`btrfs_update_time`,
`btrfs_dirty_inode`, fs/btrfs/inode.c, cited in the model). (3) after the kernel's writeback: an
ordered extent's completion updates the inode item in a transaction, which
the commit then covers; before it, the commit does not write delalloc
(without `flushoncommit`: `btrfs_start_delalloc_flush`,
fs/btrfs/transaction.c, cited in the model). The same `sync_file_range`
first applies. File `fsync` on btrfs idle: measured none (24.8).

### Candidates ruled out or placed

| Step | Verdict |
|---|---|
| `fdatasync` | same barrier and flush paths as `fsync`; no help |
| `sync_file_range` alone | data only; no journal, no flush; useful as the first half of (3) |
| `FS_IOC_FIEMAP` with delalloc extents | would show unwritten delalloc without I/O if the extent tree is cached (ext4_fiemap); not read; not needed if `sync_file_range` is used |

## E. A dropped inode, and descriptors

- `open_by_handle_at` goes through `exportfs_decode_fh_raw`
  (fs/exportfs/expfs.c) with `vfs_dentry_acceptable` (fs/fhandle.c).
  - ext4: `ext4_nfs_get_inode` calls `ext4_iget`, which reads the inode's
    table block when it is not in the buffer cache (24.8 measured R=1 block
    asked for, 4 read with read-ahead on a cold inode).
  - xfs: `xfs_nfs_get_inode` calls `xfs_iget` with `XFS_IGET_UNTRUSTED`:
    a cache miss reads the inode cluster, and the untrusted check goes
    through the inode btree first. More reads than ext4 (**inference**; the
    inode btree path in `xfs_imap` was not read).
  - A **directory** whose dentry is disconnected is also reconnected up to
    the root (`reconnect_path`: `get_parent` and `get_name` read parent
    directory blocks). A non-directory does not reconnect when the
    filesystem is not exported with subtree checking. **source**
  All of these are reads: they wake a sleeping disk too.
- `fsync` itself does no reads on an idle inode in memory. A descriptor
  kept open pins the inode, so no read comes. **`O_PATH` cannot be used**:
  `fsync(2)` uses `fdget`, which rejects `FMODE_PATH` files, so it returns
  `EBADF` (fs/sync.c `do_fsync`; `__fget_light` mask; **inference**: the mask
  was not re-read). Use `O_RDONLY`; dcfs runs as root, so permissions do not
  stop a regular file.
- **One directory fsync of the root for all**: on **ext4** yes for every
  journaled change (full commit, D above). On **xfs** no: it forces only the
  root's own last logged sequence (`xfs_log_force_inode`), 0 if none.
  On **btrfs** no for `fsync` (it logs that directory), but the START_SYNC
  and WAIT_SYNC ioctls on the root's descriptor commit the whole
  filesystem.

## F. Does a cache flush wake a disk in standby?

- **What the kernel does.** `blkdev_issue_flush` (block/blk-flush.c) is an
  empty `REQ_PREFLUSH` write. `submit_bio_noacct` (block/blk-core.c) strips
  `REQ_PREFLUSH | REQ_FUA` and completes an empty bio at once when
  `!bdev_write_cache(bdev)`; `blk_insert_flush` skips the sequence when the
  queue has no write cache. `sd` sets `BLK_FEAT_WRITE_CACHE` from the
  device's write-cache-enabled bit (drivers/scsi/sd.c); for libata the
  bit comes from the emulated caching page. So **a device with its volatile
  cache off or absent gets no flush**; `/sys/block/DEV/queue/write_cache`
  says which. For a device with a cache, the block layer keeps no "cache is
  clean" state: every flush goes to the device. libata translates the
  SCSI flush to `ATA_CMD_FLUSH(_EXT)` (`ata_scsi_flush_xlat`,
  drivers/ata/libata-scsi.c) with no check. **source**
- **What the standards say.** ATA/ATAPI-6 (the draft d1410r3a) section
  6.11.3: in Standby (PM2) "when a media access is required, the device
  shall make a transition to the PM0: Active mode", and the device "may take
  as long as 30 s" to respond. Section 8.12 (FLUSH CACHE) does not say
  whether a flush with an empty cache requires media access. So whether it
  wakes a standby disk is **not documented** in what I could read. An old
  vendor manual (Seagate ST610712DE, from a search result; I did not read
  it) is reported to mark FLUSH CACHE as one that spins the drive up; that
  is one drive's statement. I did not read ACS-4 or SBC. A current ACS text
  must be read before this is called settled.
- 24.8's "Today's `syncfs` flush would wake it at the same moment" assumes
  a flush wakes the disk; this note does not rest on it either way. It needs
  the hardware test below.

## Table: row kind, step, I/O when the kernel is already done

"Idle I/O" is what the step does when the kernel has written everything and
committed it. "Rests on" says which facts are documented and which rest on
source alone ([the rule](/docs/rules/design/undocumented-kernel-behaviour.md)).

| Filesystem | Row kind | Step | Idle I/O | Rests on |
|---|---|---|---|---|
| ext4 | (1) new file | `fsync` of the parent (or of the root fd) | none (measured, 24.8) | documented: a directory fsync makes its entries durable (`fsync(2)`). Source only: that it commits the whole journal, so the inode too (K1) |
| ext4 | (2) chmod, chown, times, xattr | `fsync` of any directory on the filesystem | none | source only (K1) |
| ext4 | (3) size and mtime of writes | `sync_file_range(WAIT_BEFORE\|WRITE\|WAIT_AFTER)` of the file, then the directory fsync | none | `sync_file_range`: documented. That its flags start no flush and need no journal: source (K2). That writeback's journalled size is in the commit: source (K1) |
| ext4 | any, with a failed idle abort | clear at the next qualifying change (A) instead of probing | none extra | source only: handle-start errors, order of abort and sequence, the swallowing in `ext4_dirty_inode` (K3, K4) |
| ext4 | any | file `fsync` (to avoid) | one flush, no write; none with `nobarrier` | source only (K5) |
| xfs | (1) new file | `fsync` of the parent | none | source only (K6) |
| xfs | (2), (3) | `fsync` of the file | one flush, no write | source only (K7) |
| xfs | any, failed log | `getxattr` on a cached inode | none | source (K8); 24.8 measured it |
| btrfs | (1), (2) | `START_SYNC` then `WAIT_SYNC` on any descriptor | none when no transaction runs (not measured) | ioctls are documented in `btrfs-ioctl`; the no-I/O case is source only (K9) |
| btrfs | (3) | `sync_file_range` first, then the commit | none | as above |
| btrfs | failed commit | `statvfs` `ST_RDONLY`, or `START_SYNC` returning `EROFS` | none | `statvfs` flag: measured (24.8); `START_SYNC` `EROFS`: source (K9) |
| all | dropped inode | `open_by_handle_at`: inode read(s) | a read per miss (ext4 one block, more with read-ahead; xfs more) | source (K10) |
| all | a held `O_RDONLY` descriptor | `fsync` on it | none for the lookup | `O_PATH` refused: man `open(2)` documents it as only for non-I/O use; source for `fsync` (K10) |
| all | a device with a volatile cache in standby | a flush | unknown: might spin up | not documented; hardware test (K11) |

## Kernel-facts tests the table needs

Each one line, in the style of `test/qemu/guest/kernel_facts_test.cc`.
Kernels: 6.18 first (russ, 2026-12-22); 6.12 and 7.3 only for the facts the
source diff touched, none here differ in behaviour.

- **K1** ext4: after a create, a chmod and a kernel commit, a directory
  `fsync` of an unrelated directory sends no bio, and a power cut (dm-log-writes
  replay) after it keeps both changes.
- **K2** ext4, xfs: `sync_file_range` with all three flags on a clean file
  sends no bio; on a dirty one it writes and sends no flush.
- **K3** ext4: after a dm error target and a failed idle commit, a directory
  `fsync` returns 0, `mkdir` returns `EROFS`, and in a second run the first
  `chmod` returns 0 and the second `EROFS` (and with `errors=continue`
  every `chmod` returns 0). Run as `kernel_facts_ext4_fsync_test`, which
  corrects it: with `errors=continue` the second chmod fails too; the second
  answer is EIO before Linux 6.15; a same-size truncate and a buffered write
  also fail first.
- **K4** ext4: a failed write only of a metadata home location (dm
  error on one range) leaves the journal not aborted, a `mkdir` succeeds, and
  `syncfs` returns `EIO` once (pins A.3). Run as
  `kernel_facts_ext4_fsync_test` (a write that fails after the root's
  fsync, not a dm range), which corrects it: the `mkdir` fails with EIO.
- **K5** ext4: an idle file `fsync` sends exactly one flush bio and no
  write; with `nobarrier` none.
- **K6** xfs: a create, then a log-worker push, then a parent directory
  `fsync` sends no bio, and a dm-log-writes replay shows the file.
- **K7** xfs: an idle file `fsync` sends one flush and no write.
- **K8** xfs: after a failed log write, `getxattr` of a name that does not
  exist returns `EIO`, and a directory `fsync` returns 0.
- **K9** btrfs: `START_SYNC` then `WAIT_SYNC` with no running transaction
  sends no bio; after a failed background commit `START_SYNC` returns `EROFS`
  and `statvfs` has `ST_RDONLY`, with `WAIT_SYNC` of the old transid 0.
- **K10** ext4, xfs: `open_by_handle_at` of a cold file and of a cold
  directory counts the reads it sends; with a held `O_RDONLY` descriptor
  and `drop_caches`, `fsync` sends none; `fsync` of an `O_PATH` descriptor
  returns `EBADF`.
- **K11** real hardware (russ's runbook, phase 21): `hdparm -y`, then an
  empty flush (`hdparm -F`), then `hdparm -C`: does the disk stay in
  standby? Repeat with a directory `fsync` on an idle filesystem.
- **K12** xfs: after a change to file A and a later change to file B, an
  `fsync` of B survives a dm-log-writes replay with A's change present
  (the "later inode covers earlier" claim).

## Not done

- Nothing was run. The mount-option read for `nobarrier`, whether xfs and
  btrfs sync a new file's inode with its directory, and the btrfs directory
  `fsync` were not read in source.
- ext4 remount, fast commit, `EXT4_IOC_CHECKPOINT` costs measured, the
  xfs inode btree read cost, SBC, ACS-4.
- v6.12 and v7.3-rc7 were compared for the functions named; I did not diff
  every function in this note.
