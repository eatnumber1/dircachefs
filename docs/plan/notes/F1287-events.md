# F1287(c): events that say the backing filesystem committed or wrote back

Researched by: claude-sonnet-5-5 (from the commit trailer; route and effort
unknown, no run record found)
Fact-checked by: agy/gemini-4-hydrogen-medium (2026-12-01): CHECKED, 43
claims supported, 0 not supported, 0 cannot tell, on the note at 505d28ff5
(run hamming-f1287i-factcheck)

Status: written by a writing worker (claude-sonnet-5-5) from kernel source
read at Linux v6.18 and v6.12 and from one guest test, and fact-checked by a
model of another family as
[research notes](/docs/rules/process/research-notes-fact-checked.md) asks.
The only changes after the checked text are this head, the red-run
paragraph, which names the two mutated tests instead of their line numbers,
and the two capture paragraphs, which name commit 865627f3e instead of the
review tip.

Question: which event can the dcfs daemon wait on that says the backing
filesystem (ext4, xfs, btrfs) finished a journal or transaction commit, or
writeback; and does each rest on a documented API? A kernel invariant dcfs
relies on is pinned by a test
([kernel invariants are pinned](/docs/rules/style/kernel-invariants-pinned.md),
russ, 2026-10-18); the guest test below is that pin. No rule file says that
a documented API must be preferred to a kernel fact, so this note claims no
such ordering: it reports, per source, whether a documented API exists.

Every claim below was re-read by `git show vX:PATH` or
`git grep -n PATTERN vX -- PATH` in `~/Sources/linux` (tags v6.18 and v6.12;
the working tree is 7.3-rc7 and was not used), or shown by the guest test of
`test/qemu/guest/kernel_facts_btrfs_commit_test.cc`. A claim read in one
version only says so. Kernel citations are `path:symbol`, the version once.
What could not be verified is in "Unverified" at the end.

## Answers in brief

**A. btrfs.** `BTRFS_IOC_WAIT_SYNC` can wait for the natural commit of the
running transaction, without `BTRFS_IOC_START_SYNC`, if given the running
transaction's id; given 0 it does not wait for a running transaction at all.
The id comes from `BTRFS_IOC_FS_INFO` with `BTRFS_FS_INFO_FLAG_GENERATION`
(no commit forced). None of the four ioctls checks a capability in the
kernel source (v6.18 and v6.12, all four handlers). Waiting does not change
when the commit happens. Only the names of the ioctls are documented (a
header with `#define`s and no description); the one documented API with text
is the `FS_INFO` flag comment in the uapi header
`include/uapi/linux/btrfs.h`. The guest test shows all of it.

**B. ext4.** Fast commit is off on the filesystems the repository makes
(its `mke2fs.conf` does not list `fast_commit`) and so on the guest's disks.
Where it is on, an `fsync` of a regular file can be durable with no
`jbd2:jbd2_end_commit` event; the transaction is committed in full later.
Even with fast commit off, `fdatasync` of an overwrite whose transaction is
already committed, and an `O_DSYNC` direct write that goes out with FUA, are
durable without that event. `ext4:ext4_fc_commit_stop` covers fast commits,
and is itself not a durability event on every path (below).

**Overall.** Every event source here is a tracepoint, a procfs/sysfs read or
a blocking ioctl. The only documented API that blocks until a commit is the
btrfs ioctl pair, and its documentation is the header's `#define`s. No
documented API tells a daemon that ext4 or xfs committed, or that writeback
finished. Tracepoints are documented as a mechanism, not their fields, and the
kernel's BPF documentation says they are not a stable ABI.

## Question A: btrfs

### What each ioctl does (v6.18 and v6.12)

`fs/btrfs/ioctl.c:btrfs_ioctl` dispatches `BTRFS_IOC_SYNC`,
`BTRFS_IOC_START_SYNC`, `BTRFS_IOC_WAIT_SYNC` and `BTRFS_IOC_FS_INFO` with no
`capable()` or `ns_capable()` check on any of the four. The dispatch and the
handlers `btrfs_ioctl_start_sync`, `btrfs_ioctl_wait_sync` and
`btrfs_ioctl_fs_info` were read at both v6.18 and v6.12 and have none; the
`BTRFS_IOC_SYNC` case of `btrfs_ioctl` has none at either version. The file
descriptor decides which filesystem.

- `fs/btrfs/ioctl.c:btrfs_ioctl_wait_sync`: `u64 transid = 0;` (comment: "By
  default wait for the current transaction."), overwritten from the user
  argument if one is passed; then `btrfs_wait_for_commit(fs_info, transid)`.
- `fs/btrfs/transaction.c:btrfs_wait_for_commit`:
  - `transid != 0` and `transid <= btrfs_get_last_trans_committed`: returns 0
    at once.
  - `transid != 0`, not yet committed: finds the transaction in `trans_list`
    and waits for `TRANS_STATE_COMPLETED` whatever state it is in. A
    transaction that is still `RUNNING` is waited for until it commits by
    itself. If no such transaction exists (it was removed uncommitted) the
    result is `-EINVAL`.
  - `transid == 0`: looks for the newest transaction whose state is at least
    `TRANS_STATE_COMMIT_START` and not `COMPLETED`; if there is none, returns
    0 at once. A running transaction that has not started to commit is not
    waited for.
  - after the wait it returns the transaction's `aborted` value.
- `fs/btrfs/transaction.c:wait_for_commit` uses `wait_event`, which sleeps in
  `TASK_UNINTERRUPTIBLE` (`include/linux/wait.h:wait_event`, v6.18). A signal
  does not end the wait. It also waits for earlier transactions that have not
  finished.
- `fs/btrfs/ioctl.c:btrfs_ioctl_start_sync`: runs `btrfs_orphan_cleanup`,
  then `btrfs_attach_transaction_barrier`; with no running transaction
  (`-ENOENT`) it returns `btrfs_get_last_trans_committed` and commits
  nothing; otherwise it calls `btrfs_commit_transaction_async` and returns
  that transaction's id. `fs/btrfs/transaction.c:btrfs_commit_transaction_async`
  sets `BTRFS_FS_COMMIT_TRANS`, wakes the commit thread and waits for
  `COMMIT_START`. So START_SYNC forces the commit; it is the way to learn the
  id only by forcing.
- `BTRFS_IOC_SYNC` is `btrfs_start_delalloc_roots`, then
  `fs/btrfs/super.c:btrfs_sync_fs` with `wait` = 1, which commits in the
  calling task (`btrfs_commit_transaction`), or returns 0 without a commit
  when no transaction is running and `BTRFS_FS_NEED_TRANS_COMMIT` is clear.
- `fs/btrfs/ioctl.c:btrfs_ioctl_fs_info`: with
  `BTRFS_FS_INFO_FLAG_GENERATION` it fills `generation` from
  `fs/btrfs/fs.h:btrfs_get_fs_generation` (`fs_info->generation`) and the
  `fsid`.

### The running transaction's id, without forcing a commit

`fs/btrfs/transaction.c:join_transaction` makes a transaction only when a
change joins one: it increments the generation, gives the new transaction
`transid = fs_info->generation`, state `RUNNING`, and a start time. At mount,
`fs/btrfs/disk-io.c:init_tree_roots` sets the last committed id to the
generation. So `fs_info->generation` is the running transaction's id while one
runs, and the last committed id when none does. A daemon that reads
`FS_INFO.generation` and passes it to `WAIT_SYNC` therefore returns at once
when nothing runs, and at the natural commit when something does. The
`generation` can name a later transaction than the one a waiter meant:
`btrfs_commit_transaction` clears the running transaction before it writes the
super blocks, and a change that joins after that makes the next one (so the
wait is then for the next commit, a longer wait, never a shorter one).

### When the natural commit happens

`fs/btrfs/disk-io.c:transaction_kthread` commits when the running
transaction's age, in whole seconds, has reached the commit interval, or
`BTRFS_FS_COMMIT_TRANS` is set, or the state is at least `COMMIT_PREP`; with
no running transaction it does nothing. The interval is
`fs/btrfs/fs.h:BTRFS_DEFAULT_COMMIT_INTERVAL` (30) unless the `commit=`
mount option (`fs/btrfs/super.c`, `fsparam_u32`; 0 means the default) sets
it. `fs/btrfs/super.c:btrfs_reconfigure` runs `sync_filesystem` (a forced
commit) and wakes the thread, so a remount that changes `commit=` commits.
The waiters are never looked at by the thread: waiting adds a reference to
the transaction and nothing else, so waiting does not move the commit.

### After an abort, and with nothing running (code reading, not run)

`join_transaction` returns `-EROFS` after a filesystem error and the aborted
transaction's error for an aborted running one; with `TRANS_ATTACH` and no
transaction it returns `-ENOENT`. `start_transaction` (v6.18) tests
`BTRFS_FS_ERROR` first and returns `-EROFS`, so `START_SYNC` after an abort
fails with `-EROFS` after `btrfs_orphan_cleanup`. `WAIT_SYNC(0)` may return 0
without a commit; an uncommitted transaction removed from the list gives
`-EINVAL`; an id at or below the last committed one gives 0.
`fs/btrfs/messages.c:__btrfs_handle_fs_error` forces read-only and sets the
error without marking a transaction aborted, so a waiter can be released
(result 0) with no commit. Not run in a guest; see "Unverified".

### The commit tracepoint

`include/trace/events/btrfs.h:btrfs_transaction_commit` has `fsid`,
`generation` (`fs_info->generation` at trace time) and `root_objectid`; the
print format is `%pU: root=%llu(%s) gen=%llu`. It is emitted at four sites
(`fs/btrfs/transaction.c:btrfs_commit_transaction`, `:cleanup_transaction`,
`fs/btrfs/disk-io.c:warn_about_uncommitted_trans`, `:btrfs_cleanup_transaction`;
the same four at v6.12), so it also fires for a transaction that was torn
down, not committed. In `btrfs_commit_transaction` it is traced after the
last-committed id is set, the state is `COMPLETED` and the waiters are woken
(`wake_up` of `commit_wait`); `btrfs_scrub_continue`, the reset of
`current->journal_info` and the free of the handle follow it (v6.18). So a
waiter can return before the event is traced, and `generation` can be the
next transaction's (see above).

### Fsync and the event

`fs/btrfs/file.c:btrfs_sync_file` logs the file into the log tree and writes
the log (`fs/btrfs/tree-log.c:btrfs_sync_log` writes the super blocks), so an
fsync is durable with no transaction commit and no event; it falls back to
`btrfs_commit_transaction` when it cannot log.

### What documents it

- `include/uapi/linux/btrfs.h` (v6.18, v6.12): `BTRFS_IOC_SYNC` is
  `_IO(BTRFS_IOCTL_MAGIC, 8)`, `BTRFS_IOC_START_SYNC` is
  `_IOR(BTRFS_IOCTL_MAGIC, 24, __u64)`, `BTRFS_IOC_WAIT_SYNC` is
  `_IOW(BTRFS_IOCTL_MAGIC, 22, __u64)`. No comment describes them (the line
  above each `#define` is another ioctl's): **only the names exist.**
  `BTRFS_IOC_FS_INFO` is `_IOR(BTRFS_IOCTL_MAGIC, 31, ...)`; the flag has the
  comment "Request information about filesystem generation"
  (read verbatim in both versions).
- `Documentation/` of both versions names none of the ioctls, and
  `Documentation/filesystems/btrfs.rst` points to the external
  `https://btrfs.readthedocs.io` (not fetched, not read: unverified). No page
  in `Documentation/` describes `/sys/fs/btrfs`.
- The man pages are outside the trees this worker may read: unverified.

### Sysfs

`fs/btrfs/sysfs.c` shows `generation` (`fs_info->generation`) and
`commit_stats` (commit count, last, max and total commit time; v6.18 adds the
current commit's time). No `sysfs_notify` in `fs/btrfs/sysfs.c` (only in
`fs/btrfs/fs.c`, v6.18, and `fs/btrfs/ioctl.c`, v6.12, for
`exclusive_operation`), so reading them means polling.

### The guest test

`test/qemu/guest/kernel_facts_btrfs_commit_test.cc` mounts a btrfs of its own
(no dcfs, whose syncs would force commits), sets `commit=5` or `commit=3600`
by remount, enables `events/btrfs/btrfs_transaction_commit` in a tracefs
instance and reads `trace_pipe` with a blocking read (no sleeps in place of
events; time is only a lower bound). The cases:

1. `WaitingForTheRunningTransidDoesNotForceIt`: a change starts a transaction
   (the generation grows); `WAIT_SYNC(transid)` returns 0 only after at least
   `commit - 1` seconds (the thread counts whole seconds), and the next
   commit event is by `btrfs-transacti`, the kernel thread, not the caller.
   So the wait is for the natural commit and none was forced.
2. `ZeroDoesNotWaitForARunningTransaction`: with `commit=3600`,
   `WAIT_SYNC(0)` returns at once; a second change leaves the generation
   unchanged (the same transaction still runs, nothing committed); and
   `WAIT_SYNC(transid + 1)`, an id that does not exist, is `-EINVAL`.
3. `StartSyncForcesACommitAndStartsNoTransaction`: `START_SYNC` returns the
   running id, the commit event follows without waiting for the interval, and
   it starts no transaction when none runs.
4. `AnUnprivilegedUserMayForceAndAwaitACommit`: a child with uid 1000 and no
   groups gets the generation from `FS_INFO` and succeeds with `START_SYNC`
   and `WAIT_SYNC`. It calls three of the four ioctls; `BTRFS_IOC_SYNC` is
   not tried, so for it "no capability check" rests on the source alone.

The test pins existing kernel behaviour, so no code of dcfs failed first. What
shows the test can fail is a run with two deliberately wrong expectations (the
wait is shorter than `commit - 1` seconds; the generation after the second
change is `transid + 1`). The run was made on the test source of commit
865627f3e with those two lines changed
(in `WaitingForTheRunningTransidDoesNotForceIt`, `EXPECT_GE` became
`EXPECT_LT`; in `ZeroDoesNotWaitForARunningTransaction`, the generation check
`IsOkAndHolds(transid)` became `IsOkAndHolds(transid + 1)`) and the change then
reverted, so the line numbers in the capture are those of that run and the
mutated source is not committed.
`bazel test --nocache_test_results //test/qemu:kernel_facts_btrfs_commit_test`
fails two of the four tests, and the other two pass. The capture was written
by a shell script that writes the header, then appends the output of the
Bazel command (a redirection, not a hand edit), on 2026-12-01 at 18:56
(-08:00); the guest console's carriage returns were
removed in that pipeline with `tr -d '\r'` and nothing else was changed.

```capture=docs/plan/notes/F1287-events/captures/commit-test-red.txt
[ RUN      ] BtrfsCommitFactsTest.ZeroDoesNotWaitForARunningTransaction
test/qemu/guest/kernel_facts_btrfs_commit_test.cc:267: Failure
Value of: Generation(root_)
Expected: is OK and has a value that is equal to 12
  Actual: 11
```

The first failure, in the same capture, reports the wait it measured against
the 4 s bound; the summary names both:

```capture=docs/plan/notes/F1287-events/captures/commit-test-red.txt
[  PASSED  ] 2 tests.
[  FAILED  ] 2 tests, listed below:
[  FAILED  ] BtrfsCommitFactsTest.WaitingForTheRunningTransidDoesNotForceIt
[  FAILED  ] BtrfsCommitFactsTest.ZeroDoesNotWaitForARunningTransaction
```

With the right expectations all four cases pass, in a run that was executed,
not served from the cache (`--nocache_test_results`; Bazel's line shows
`Testing ...; 9s disk-cache, local`; the capture holds all of Bazel's output).
It is a separate run, made at 19:23 on the same day on 865627f3e's test
source with only `docs/testing.md` changed, with the same carriage
return removal:

```capture=docs/plan/notes/F1287-events/captures/commit-test-green.txt
//test/qemu:kernel_facts_btrfs_commit_test                               PASSED in 9.6s
```

The passing run was done once; no repeat for flakiness was done (see
"Unverified"). Bazel's output for a passing test does not include the guest's
console, so this note does not say whether the guest logged a kernel warning.

## Question B: ext4

### Which paths are durable with no `jbd2_end_commit`

`include/trace/events/jbd2.h:jbd2_end_commit` (`dev`, `sync_commit`,
`transaction`, `head`; the same at v6.12) is traced once, at
`fs/jbd2/commit.c:jbd2_journal_commit_transaction`, after the transaction is
filed as committed (`j_commit_sequence` is set). That function has no early
return (only the `goto`s `start_journal_io` and `restart_loop`), so the event
also fires after the journal aborted (`jbd2_journal_abort` is called from
inside it); it does not say the commit succeeded.
`fs/jbd2/journal.c:kjournald2` commits only when `j_commit_sequence` differs
from `j_commit_request`. The commit timer (`commit_timeout`) only wakes
`kjournald2`; the thread then sets `j_commit_request` itself, for the running
transaction and only when its `t_expires` has passed. With no running
transaction nothing sets a request, so an idle journal emits nothing. Paths
that make data durable without it (v6.18; where v6.12 differs, the text says
so):

1. **Fast commit.** `fs/ext4/fsync.c:ext4_sync_file` calls
   `ext4_fsync_journal`, which for a regular file calls
   `fs/ext4/fast_commit.c:ext4_fc_commit`. With the
   `EXT4_MOUNT2_JOURNAL_FAST_COMMIT` option it takes
   `jbd2_fc_begin_commit`, writes the fast-commit blocks, waits
   (`jbd2_fc_wait_bufs`) and ends with `jbd2_fc_end_commit`. (v6.12 differs:
   its `ext4_fc_commit` has no I/O-priority code, and its
   `jbd2_fc_begin_commit` also calls `jbd2_journal_lock_updates`. Neither
   changes when `jbd2_end_commit` fires: still not on this path.) The running
   transaction stays running and is committed in full later (by the commit
   timer, a full area, or an ineligible change:
   `Documentation/filesystems/ext4/journal.rst`, section "Journal (jbd2)":
   "Once the fast commit area fills in or if fast commit is not possible or
   if JBD2 commit timer goes off, Ext4 performs a traditional full commit").
   Other callers of `ext4_fc_commit`: `fs/ext4/extents.c` (`O_SYNC`
   fallocate), `fs/ext4/inode.c:ext4_do_writepages` (an inode with
   journalled data, `WB_SYNC_ALL`) and `:ext4_write_inode` (`WB_SYNC_ALL`,
   not `for_sync`). Directories and special files take
   `ext4_force_commit`, a full commit.
2. **Already committed.** With fast commit off, `ext4_fc_commit` is
   `fs/jbd2/journal.c:jbd2_complete_transaction`, which returns 0 without
   waiting when the transaction is already committed. With it on,
   `jbd2_fc_begin_commit` returns `-EALREADY` and `ext4_fc_commit` returns 0
   after a `SKIPPED` stop event. In both, `fdatasync` of an overwrite whose
   transaction is committed is made durable by `ext4_sync_file`'s
   `blkdev_issue_flush`: `fs/ext4/fsync.c:ext4_fsync_journal` sets
   `needs_barrier` only when `JBD2_BARRIER` is in `journal->j_flags` (the
   default; the `nobarrier` mount option clears it, and then no flush is
   issued at all) and `jbd2_trans_will_send_data_barrier` is false, which it is
   for a committed transaction. No jbd2 event.
3. **No journal.** `ext4_fsync_nojournal` writes the buffers and flushes: no
   jbd2 event at all.
4. **Direct I/O with `O_DSYNC`.** `fs/iomap/direct-io.c:iomap_dio_bio_iter`
   sends a pure overwrite as `REQ_FUA`, and `iomap_dio_rw` then clears
   `IOMAP_DIO_NEED_SYNC`, so `ext4_sync_file` is not called. At v6.18 the
   conditions are: the mapping is `IOMAP_MAPPED` and not `IOMAP_F_NEW`, and
   `fs/iomap/direct-io.c:iomap_dio_can_use_fua` holds: neither
   `IOMAP_F_SHARED` nor `IOMAP_F_DIRTY` is set, `IOMAP_DIO_WRITE_THROUGH` is
   set, and the device has no volatile write cache or supports FUA
   (`bdev_write_cache`, `bdev_fua`). `IOMAP_DIO_WRITE_THROUGH` is set only for
   `O_DSYNC`, not `O_SYNC` (`IOCB_SYNC`). `IOMAP_F_DIRTY` comes from
   `fs/ext4/inode.c:ext4_inode_datasync_dirty`. v6.12 has the same
   conditions inline in `iomap_dio_bio_iter` (`use_fua`, under
   `iomap->type == IOMAP_MAPPED` after the `IOMAP_F_NEW` test). ext4 uses it
   (`fs/ext4/file.c:ext4_dio_write_iter`, `iomap_dio_rw`), as does xfs
   (`fs/xfs/xfs_file.c:xfs_file_dio_write_aligned`); xfs
   reports `IOMAP_F_SHARED` for a copy-on-write mapping
   (`fs/xfs/xfs_iomap.c`, v6.18), which rules FUA out there.
5. **`sync_fs`.** `fs/ext4/super.c:ext4_sync_fs` starts and waits for a full
   commit (`jbd2_journal_start_commit`, `jbd2_log_wait_commit`), so it does
   emit the event (when a transaction has something to commit).

### Is fast commit on?

`fs/ext4/super.c` sets `EXT4_MOUNT2_JOURNAL_FAST_COMMIT` when the
`fast_commit` feature is in the superblock (the guard
`ext4_has_feature_fast_commit`), and clears it for
`data=journal` and for a mount with no journal. With `CONFIG_EXT4_DEBUG` the
mount option `fc_debug_force` (`fs/ext4/super.c:Opt_fc_debug_force`) sets the
same option; no mount in `test/` or `dcfs/` passes it (searched), and whether
the guest kernel has `CONFIG_EXT4_DEBUG` was not read. `Documentation` says
"This feature needs to be enabled at mkfs time"
(`Documentation/filesystems/ext4/journal.rst`, v6.18). The repository's
`third_party/e2fsprogs/mke2fs.conf` lists the ext4 features
`has_journal`, `extent`, `huge_file`, `flex_bg`, `metadata_csum`,
`metadata_csum_seed`, `64bit`, `dir_nlink`, `extra_isize` and `orphan_file`:
no `fast_commit`, so a filesystem made
by the tests' `mke2fs` has it off (`third_party/e2fsprogs/mke2fs_conf_test.sh`
checks the features). Nothing in `test/`, `dcfs/` or `tools/` sets
`fast_commit` (searched). The production disks are the maintainer's: not
known to this note.

### What covers fast commits

- Tracepoints `ext4:ext4_fc_commit_start` (`dev`, `tid`) and
  `ext4:ext4_fc_commit_stop` (`dev`, `nblks`, `reason`, `num_fc`,
  `num_fc_ineligible`, `nblks_agg`, `tid`): `include/trace/events/ext4.h`,
  same fields at v6.12. The stop event is traced in
  `fs/ext4/fast_commit.c:ext4_fc_update_stats`. `reason` is
  `EXT4_FC_STATUS_OK` (0), `INELIGIBLE`, `SKIPPED` or `FAILED`
  (`fs/ext4/fast_commit.h`). It fires after the fast commit finished for
  `OK`, and after the fallback full commit for `INELIGIBLE` and failure of
  the write (`jbd2_fc_end_commit_fallback` waits through
  `jbd2_complete_transaction`); it fires **before** the full commit for a
  commit that "couldn't start" (`jbd2_fc_begin_commit` failed: `-EIO`,
  `-EINVAL` when no full commit has happened yet), because
  `ext4_fc_commit` updates the stats and then calls
  `jbd2_complete_transaction`. `ext4_sync_file` may still issue a device
  flush after `ext4_fc_commit` returns. So the stop event is not an
  "everything durable" signal.
- `/proc/fs/ext4/<dev>/fc_info` (`fs/ext4/sysfs.c`,
  `proc_create_single_data`): counters, no poll support, so it is read by
  polling. Not in `Documentation/` at v6.18 or v6.12.
- `/proc/fs/jbd2/<dev>-<pid>/info` (`fs/jbd2/journal.c:jbd2_info_proc_ops`:
  open, read, lseek, release; no `proc_poll`): a transaction count and
  averages; `fs/proc/inode.c:proc_reg_poll` gives a default (always ready)
  mask when there is no `proc_poll`, so a poll never blocks. Not in
  `Documentation/admin-guide/ext4.rst` (it has `<file:fs/jbd2/>` only).
- ext4 sysfs: `sysfs_notify` only for `errors_count`
  (`fs/ext4/sysfs.c:ext4_notify_error_sysfs`, both versions); no commit
  counter notifies.

## Other sources

### xfs (v6.18 and v6.12, same code)

- `fs/xfs/xfs_trace.h:xlog_iclog_class` (`dev`, `state`, `refcount`,
  `offset`, `flags`, `lsn`, `caller_ip`): `xlog_iclog_callbacks_done` is
  traced at `fs/xfs/xfs_log.c:xlog_state_do_iclog_callbacks`, after
  `xlog_cil_process_committed` ran the callbacks of an iclog whose I/O
  finished. An iclog with no callbacks is cleaned without the event
  (`xlog_state_iodone_process_iclog`). The event carries `dev`, not a
  transaction; the `lsn` is the iclog's header LSN.
- Idle: `fs/xfs/xfs_log.c:xfs_log_worker` runs every `xfssyncd_centisecs`
  (`Documentation/admin-guide/xfs.rst`, default 3000 = 30 s), and when
  `xfs_log_need_covered` says so it logs a dummy superblock transaction
  (`xfs_sync_sb`) to cover the log; those produce callbacks and so the event,
  at most twice after activity, until the log is covered. Once the log is
  covered, `xfs_log_need_covered` is false and the worker takes its other
  branch, `xfs_log_force(mp, 0)`, which writes out an iclog only if something
  is pending, so a covered idle log emits none. (Inferred from the code; the
  "twice" is not traced through the covering states; not run.)
- Failure: `xlog_ioend_work` forces a shutdown on an I/O error and still calls
  `xlog_state_done_syncing`, but that does not set `XLOG_STATE_DONE_SYNC` on a
  shut-down log, so the iclog whose write failed stays `XLOG_STATE_SYNCING`;
  `xlog_state_iodone_process_iclog` stops at a `SYNCING` iclog, so the event
  is not traced for it. Its callbacks run through
  `xlog_state_shutdown_callbacks` (from `xlog_force_shutdown`), which calls
  `xlog_cil_process_committed` and does not trace `xlog_iclog_callbacks_done`.
  The event can still fire for another iclog that had already reached
  `DONE_SYNC`. Same at v6.12 (`fs/xfs/xfs_log.c:xlog_ioend_work`,
  `xlog_state_done_syncing`, `xlog_state_iodone_process_iclog` and
  `xlog_state_shutdown_callbacks` read at v6.12 and v6.18; not run).
- `fs/xfs/xfs_file.c:xfs_file_fsync` makes data durable by a log force when
  the inode has a log item, and by `blkdev_issue_flush` when no log force
  happened (an overwrite under `fdatasync`/`O_DSYNC`): then no iclog event.
- `/sys/fs/xfs/<disk>/log/log_head_lsn` and `log_tail_lsn`: documented in
  `Documentation/ABI/testing/sysfs-fs-xfs` ("The log sequence number (LSN) of
  the current head of the log ... in "cycle:basic block" format"). No
  `sysfs_notify` in `fs/xfs` (both versions), so polling only.

### Writeback

`include/trace/events/writeback.h:writeback_work_class` (`name` from the bdi,
`nr_pages`, `sb_dev` (0 when the work has no `sb`), `sync_mode`, `for_kupdate`,
`range_cyclic`, `for_background`, `reason`, `cgroup_ino`), instantiated as
`writeback_written` (same at v6.12). It is traced in
`fs/fs-writeback.c:wb_writeback` after each pass of `writeback_sb_inodes` or
`__writeback_inodes_wb`, **before** `progress` is tested, so it fires when
nothing was written; and `nr_pages` is the work's remaining count. It is not
an I/O completion event and names no transaction. The flusher re-arms itself
only `if (wb_has_dirty_io(wb) && dirty_writeback_interval)`
(`fs/fs-writeback.c:wb_workfn`); `wb_check_old_data_flush` starts the
periodic pass when `get_nr_dirty_pages` is nonzero.

### Generic consumers

- **tracefs.** `Documentation/trace/ftrace.rst` (v6.18) describes
  `trace_pipe`: "Reads from this file will block until new data is retrieved"
  and that it is a consumer. `kernel/trace/trace.c:trace_poll` reports a
  `trace_pipe` readable at once when the `block` option is set (the option's
  text: "When set, reading trace_pipe will not block when polled"); otherwise
  `ring_buffer_poll_wait`. So `epoll` on `trace_pipe` wakes on events only
  with `block` cleared; a blocking `read` (the test's way) always waits.
  `Documentation/trace/events.rst` documents the per-event `enable` file.
- **perf.** `kernel/events/core.c:perf_poll` wakes a poller from the mmapped
  ring buffer (`event->rb`); with no buffer it returns `EPOLLHUP`.
  `kernel/trace/trace_event_perf.c:perf_trace_event_perm` calls
  `perf_allow_tracepoint` only for a raw-sample (`PERF_SAMPLE_RAW`) event
  (and not for a per-task event on a `TRACE_EVENT_FL_CAP_ANY` tracepoint); a
  counting-only event passes without it.
- **BPF.** `include/linux/capability.h:bpf_capable` and `:perfmon_capable`
  (each also allowed by `CAP_SYS_ADMIN`); `kernel/bpf/syscall.c:bpf_prog_load`
  refuses a type other than socket filter and cgroup skb without `CAP_BPF`
  and a `kernel/bpf/syscall.c:is_perfmon_prog_type` type (tracepoint, kprobe,
  tracing, ...) without `CAP_PERFMON`. `kernel/trace/Kconfig:BPF_EVENTS`
  needs `BPF_SYSCALL` and `(KPROBE_EVENTS || UPROBE_EVENTS) && PERF_EVENTS`;
  `kernel/bpf/Kconfig:BPF_SYSCALL` defaults to `n`.
  `Documentation/bpf/bpf_design_QA.rst`: "Are tracepoints part of the stable
  ABI? A: NO. Tracepoints are tied to internal implementation details hence
  they are subject to change and can break with newer kernels."
  `Documentation/bpf/ringbuf.rst` gives motivation and advantages of the ring
  buffer over the per-CPU perf buffer and recommends nothing.
  `Documentation/trace/tracepoints.rst` says what tracepoints are and says
  nothing about the stability of their fields (neither "ABI" nor "stable"
  occurs in it).
- **Guest kernel.** `third_party/linux/required_options.txt` lists
  `CONFIG_BPF`, `BPF_SYSCALL`, `BPF_EVENTS`, `PERF_EVENTS`,
  `DEBUG_INFO_BTF`, `DEBUG_INFO_BTF_MODULES` as `builtin` and
  `KPROBE_EVENTS`; the file does not turn anything on, it is checked against
  Alpine's `/boot/config-*` (`third_party/linux:kernel_config_test`).
  `FANOTIFY` is only named in a comment as left off; whether Alpine builds it
  was not read. `CONFIG_INOTIFY_USER=y` is listed.
- **Existing dcfs use.** `test/qemu/cost_attribution_main.cc` calls
  `SYS_bpf` (raw syscall) with a program from `test/qemu/cost_bpf.c`; dcfs
  itself has no BPF or tracepoint dependence.
- **fanotify, inotify.** `include/uapi/linux/fanotify.h` (v6.18) lists
  access, modify, attrib, close, open, move, create, delete, rename, mount and
  `FAN_FS_ERROR` events: none for commit or writeback.
  `Documentation/filesystems/inotify.rst` refers to the man pages for the
  interface, which were not read.
- **`/sys/block/<dev>/stat`.** `Documentation/block/stat.rst` documents 17
  counters (read, write, discard and flush I/Os and ticks, `in_flight`), by
  polling; no `sysfs_notify` in `block/` of v6.18 or v6.12 (searched).

## Table

"Wakes" means a blocking call or poll returns with no repeated reading.
"Documented" is what the kernel tree itself says (`Documentation/`, uapi
headers); a man page was not readable here. "6.12/6.18": same code in both
unless a cell says otherwise.

| Source | Documented API, which | Wakes without polling | Privilege / config | 6.12 and 6.18 | Names filesystem and transaction | Verified how |
|---|---|---|---|---|---|---|
| btrfs `BTRFS_IOC_WAIT_SYNC(transid)` | uapi `#define` only, no text | yes, blocking ioctl, uninterruptible | no capability check; the fd | same | fs: the fd; transaction: the id | source both; guest test |
| btrfs `BTRFS_IOC_WAIT_SYNC(0)` | same | no for a running transaction (returns at once); yes only for one already committing | same | same | fs: the fd | source both; guest test |
| btrfs `BTRFS_IOC_FS_INFO` + generation flag | uapi flag comment | no, a read | none found | same | fsid, generation | source both; guest test |
| btrfs `BTRFS_IOC_START_SYNC` | uapi `#define` only | yes, but forces a commit | none found | same | the id it returns | source both; guest test |
| btrfs `btrfs:btrfs_transaction_commit` | tracepoint mechanism documented; event not | yes via `trace_pipe` read, perf, BPF | tracefs access (root); BPF needs `CAP_BPF`+`CAP_PERFMON` | same fields; 4 sites both | fsid; generation (may be next transaction's) | source both; guest test |
| btrfs sysfs `generation`, `commit_stats` | not in `Documentation/` | no (no `sysfs_notify`) | none checked | `cur_commit_ms` is 6.18 only | fsid by directory | source |
| ext4 `jbd2:jbd2_end_commit` | none for the event | yes via `trace_pipe`, perf, BPF | as above; `CONFIG_FTRACE` family | same fields and one site | `dev`, transaction id | source both |
| ext4 `ext4:ext4_fc_commit_start`/`stop` | none | yes, as above | as above; fast commit must be on | same fields | `dev`, `tid` | source both |
| ext4 `/proc/fs/jbd2/*/info`, `/proc/fs/ext4/*/fc_info` | none in `Documentation/` | no (no `proc_poll`) | none checked | same | by path | source both |
| xfs `xfs:xlog_iclog_callbacks_done` | none for the event | yes, as above | as above | same fields and site | `dev`, iclog `lsn`; no transaction | source both |
| xfs sysfs `log_head_lsn`, `log_tail_lsn` | `ABI/testing/sysfs-fs-xfs` | no (no `sysfs_notify`) | none checked | same | by path | source both |
| writeback `writeback:writeback_written` | none for the event | yes, as above | as above | same fields and site | bdi name, `sb_dev` (0 with no `sb`); no transaction | source both |
| fanotify / inotify | uapi header, man pages | yes | not read | n/a | no commit or writeback event exists | v6.18 header |
| `/sys/block/*/stat` | `Documentation/block/stat.rst` | no | none | not compared | the disk | v6.18 doc |
| `perf_event_open` on a tracepoint | not read (man page) | yes with the mmapped buffer | see "perf" above | not compared | as the tracepoint | v6.18 source |
| BPF on a tracepoint | `Documentation/bpf/` | yes (ring buffer) | `CAP_BPF` and `CAP_PERFMON`; `BPF_SYSCALL` etc. | `bpf_prog_load` read at v6.18 only | as the tracepoint | v6.18 source |

## Unverified

- The man pages of the btrfs ioctls, `inotify`, `fanotify`, `perf_event_open`
  and `bpf` (outside the trees this worker may read), and
  `https://btrfs.readthedocs.io`.
- The behaviour after a btrfs abort and the "waiter released with no commit"
  case (code reading only; no fault injection was run in a guest).
- The xfs idle-covering events, including the "at most twice" count, and the
  absence of the event for the iclog whose write failed (read from the code,
  not run).
- `btrfs_reconfigure` and `start_transaction` were read at v6.18; the
  reconfigure call to `sync_filesystem` and the thread wake were also seen at
  v6.12, `start_transaction`'s `BTRFS_FS_ERROR` test was not re-read there.
- A repeat of the guest test for flakiness (one passing run only).
- That Alpine's linux-virt 6.18.66-0-virt (the guest's `uname`, in
  `commit-test-red.txt`) is the same as the v6.18 tag in the code
  read here (the tree and the Alpine package differ by stable patches).
- Whether the maintainer's production ext4 disks have `fast_commit`.
- Poll support of `/sys/fs/btrfs`, `/sys/fs/xfs` files beyond the absence of
  `sysfs_notify` in `fs/btrfs/sysfs.c`, `fs/xfs` and `block/`.
- Whether Alpine builds `CONFIG_FANOTIFY`.
- The 6.12 forms of `bpf_prog_load`, `perf_poll`, `perf_trace_event_perm`,
  `trace_poll`, the docs of the generic consumers and the block `stat`
  documentation (read at v6.18 only, as the table says).
- That a guest `trace_pipe` reader sees every event: the ring buffer can
  overrun; the test checks only the event it waits for and the fsid and
  generation it reads.
