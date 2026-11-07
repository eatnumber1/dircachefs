# Sync-Point I/O Counts That Load Cannot Move (25.28f.1)

Researched by: agy/gemini-4-argon-high (2026-11-07)
Fact-checked by: agy/claude-sonnet-5-5-medium (2026-11-07): round 1, findings
fixed in this commit

Date: 2026-11-07
Step: `25.28f.1` (`docs/plan/phases/25-style-convergence.md:25-28f`)
Prior review: `.review/product/perf2-correctness-out/report.md`,
`.review/product/perf2-correctness-2-out/report.md`,
`.review/product/perf2-factcheck-out/report.md`
Prior note: `docs/plan/notes/performance-measurement-2026-11-06.md`

Kernel citations below name `path:line` and symbol in `~/Sources/linux` at
`v7.3-rc7` (the guest runs Alpine `v3.24`'s `linux-virt` `6.18` series,
`MODULE.bazel:alpine_index`, `third_party/linux/README.md:series-not-version`).
QEMU citations name `path:line` and symbol in `~/Sources/qemu` at `v11.0.3`
(Alpine `v3.24` carries QEMU `11.0`,
`third_party/alpine/README.md:the-pin-is-the-branch`).

---

## 1. Which Sync-Point Counts Are Functions of State and Calls Alone

Benchmark `25.28f.1` compares two periodic sync-point strategies on `ext4`,
`xfs`, and `btrfs` with $N \in \{1, 100, 10000\}$ dirty directories and
dirty client file pages in the backing page cache:

- **Strategy A (`N x fsync(dir_fd)`)**: call `fsync` on each dirty
  directory file descriptor in order.
- **Strategy B (`syncfs(backing_fd)`)**: call `syncfs` once on the backing
  filesystem.

The sections below trace where each candidate count is decided in the
kernel and whether host timing can move it when timer-driven background
work (Section 2) is suppressed.

### 1.1 Why `/sys/block/<disk>/stat` Moves With Load

`test/qemu/guest/cost_lib.sh:cost_sum_disk_stats` reads `/sys/block/<disk>/stat`
(`Documentation/admin-guide/iostats.rst:1-162`, `v7.3-rc7`), which exposes
request-completion counters in `struct disk_stats`:

- **Write requests (`write I/Os`, field 5) and merges (`write merges`,
  field 6)**: `blk_account_io_done` (`block/blk-mq.c:1082-1101`, `v7.3-rc7`)
  increments `STAT_WRITE` once per completed `struct request`. Before a
  `struct bio` becomes a `struct request`, `blk_mq_attempt_bio_merge`
  (`block/blk-mq.c:3016-3026`, called at `block/blk-mq.c:3166`, `v7.3-rc7`)
  calls `blk_attempt_plug_merge` (`block/blk-merge.c:1082-1107`, called at
  `block/blk-mq.c:3020`, `v7.3-rc7`) and `blk_mq_sched_bio_merge`
  (`block/blk-mq.c:3022`, calling `blk_mq_sched_try_merge` at
  `block/blk-merge.c:1138-1168`, `v7.3-rc7`) to merge adjacent bios into
  in-flight or plugged requests and calls `blk_account_io_merge_bio`
  (`block/blk-merge.c:932-939`, `v7.3-rc7`). When the host is loaded and
  virtio-blk completions are slower, requests stay in the scheduler queue
  longer, more bios merge, `write merges` rises, and `write I/Os` falls.
  (`cost_sum_disk_stats` in `test/qemu/guest/cost_lib.sh:cost_sum_disk_stats`
  adds fields 5 and 6 to recover pre-merge submissions, but still counts
  post-`__bio_split_to_limits` fragments at `block/blk-mq.c:3157`,
  `block/blk.h:429-450`, and `bio_split_rw` at
  `block/blk-merge.c:421-427`, `v7.3-rc7`.)
- **Flush requests (`flush I/Os`)**: `blk_insert_flush`
  (`block/blk-flush.c:384-461`, `v7.3-rc7`) and `blk_kick_flush`
  (`block/blk-flush.c:276-336`, `v7.3-rc7`) batch concurrent
  `REQ_PREFLUSH` and post-data `REQ_FUA` requests across two staging queues
  (`fq->flush_queue[0]` and `fq->flush_queue[1]`). `blk_account_io_flush`
  (`block/blk-flush.c:124-133`, `v7.3-rc7`) increments `STAT_FLUSH` only
  when `fq->flush_rq` actually issues to the driver.
- **`REQ_FUA`**: `struct disk_stats` has no counter for `REQ_FUA`. On a
  device that advertises `BLK_FEAT_FUA`, `blk_insert_flush`
  (`block/blk-flush.c:384-461`, `v7.3-rc7`) computes `policy` inline
  (`block/blk-flush.c:394-405`, `v7.3-rc7`), leaves `REQ_FUA` on
  `rq->cmd_flags` (`block/blk-flush.c:412-413`, `v7.3-rc7`), and returns
  `false` on `case REQ_FSEQ_DATA:` (`block/blk-flush.c:432-438`, `v7.3-rc7`)
  without issuing a separate flush request, so `flush I/Os` does not count
  it at all.

### 1.2 Bio Submissions at `block:block_bio_queue`

`submit_bio_noacct_nocheck` (`block/blk-core.c:762-794`, `v7.3-rc7`) emits
`trace_block_bio_queue(bio)` (`block/blk-core.c:770`,
`include/trace/events/block.h:394-453`, `v7.3-rc7`) once per top-level
`submit_bio` call:

- It runs before `blk_mq_submit_bio` (`block/blk-mq.c:3104`, `v7.3-rc7`),
  before plug merging (`block/blk-merge.c:1082-1107`,
  `block/blk-mq.c:3020, 3166`, `v7.3-rc7`), before scheduler merging
  (`block/blk-mq.c:3022, 3166`, `block/blk-merge.c:1138-1168`, `v7.3-rc7`),
  and before `blk_insert_flush` (`block/blk-mq.c:3205`, `v7.3-rc7`).
- It also runs before `__bio_split_to_limits` (`block/blk-mq.c:3157`,
  `block/blk.h:429-450`, `v7.3-rc7`). On initial entry,
  `submit_bio_noacct_nocheck` sets `BIO_TRACE_COMPLETION` on `@bio` after
  emitting `trace_block_bio_queue(bio)` (`block/blk-core.c:769-775`,
  `v7.3-rc7`). If `__bio_split_to_limits` splits `@bio`,
  `bio_submit_split_bioset` (`block/blk-merge.c:119-139`, `v7.3-rc7`) calls
  `bio_split` (`block/bio.c:1957-1988`, `v7.3-rc7`), which allocates a
  clone `split` for the front sectors, advances `@bio` to the remaining
  sectors (`block/bio.c:1974`, `v7.3-rc7`), and copies
  `BIO_TRACE_COMPLETION` onto `split` (`block/bio.c:1984-1985`, `v7.3-rc7`);
  `bio_submit_split_bioset` then resubmits the remainder `@bio` via
  `submit_bio_noacct_nocheck(bio, true)` (`block/blk-merge.c:136`,
  `v7.3-rc7`, which skips `trace_block_bio_queue` because `@bio` already
  carries `BIO_TRACE_COMPLETION`) and returns `split` to `blk_mq_submit_bio`.
  Device splitting therefore does not multiply `block_bio_queue` events.
- `trace_block_bio_queue` formats `dev` (`bio_dev(bio)`), `sector`
  (`bio->bi_iter.bi_sector`), `nr_sector` (`bio_sectors(bio)`), `rwbs`, and
  `comm` (`current->comm`) (`include/trace/events/block.h:394-420, 450-453`,
  `v7.3-rc7`). `blk_fill_rwbs` (`kernel/trace/blktrace.c:2151-2220`,
  `v7.3-rc7`) encodes `REQ_PREFLUSH` as `'F'` before the operation letter
  (`kernel/trace/blktrace.c:2155-2156`, `v7.3-rc7`), `REQ_OP_WRITE` as
  `'W'` (`kernel/trace/blktrace.c:2159-2160`, `v7.3-rc7`), `REQ_FUA` as
  `'F'` after `'W'` (`kernel/trace/blktrace.c:2206-2207`, `v7.3-rc7`),
  `REQ_SYNC` as `'S'` (`kernel/trace/blktrace.c:2210-2211`, `v7.3-rc7`),
  and `REQ_META` as `'M'` (`kernel/trace/blktrace.c:2212-2213`,
  `v7.3-rc7`).
- Cgroup v2 `io.stat` (`blk_cgroup_bio_start` at `block/blk-core.c:767` and
  `block/blk-cgroup.c:2201-2243`, `v7.3-rc7`) runs only for non-root
  cgroups (`block/blk-cgroup.c:2212-2213`, `v7.3-rc7`). Unlike
  `trace_block_bio_queue`, `blk_cgroup_bio_start` guards `wbytes` with
  `BIO_CGROUP_ACCT` (`block/blk-cgroup.c:2223-2226`, `v7.3-rc7`) but
  increments `bis->cur.ios[rwd]` (`wios`) on every `submit_bio_noacct_nocheck`
  call including split remainders (`block/blk-cgroup.c:2227`,
  `block/blk-merge.c:136`, `v7.3-rc7`), attributes bios without an explicit
  `bi_blkg` to `current`'s cgroup, and records neither `REQ_PREFLUSH` nor
  `REQ_FUA`.

Whether each count derived from `block:block_bio_queue` is invariant under
timing depends on the call path (`N x fsync(dir_fd)` vs `syncfs`) and
filesystem:

1. **`N x fsync(dir_fd)` (Strategy A)**:
   - **ext4**: `ext4_sync_file` (`fs/ext4/fsync.c:128-176`, `v7.3-rc7`)
     calls `file_write_and_wait_range` (`fs/ext4/fsync.c:145`,
     `v7.3-rc7`, a no-op on directories) and `ext4_fsync_journal`
     (`fs/ext4/fsync.c:96-115, 162`, `v7.3-rc7`). Because
     `!S_ISREG(inode->i_mode)`, `ext4_fsync_journal` calls
     `ext4_force_commit(inode->i_sb)` (`fs/ext4/fsync.c:107-108`,
     `fs/ext4/super.c:6460-6463`, `v7.3-rc7`) ->
     `__jbd2_journal_force_commit` (`fs/jbd2/journal.c:498-526`,
     `v7.3-rc7`). All $N$ directory mutations joined the single open
     `journal->j_running_transaction`. The first `fsync(dir_fd_0)` commits
     that transaction (`jbd2_journal_commit_transaction` at
     `fs/jbd2/commit.c:376-1186`, `v7.3-rc7`), setting
     `journal->j_running_transaction = NULL` (`fs/jbd2/commit.c:560`,
     `v7.3-rc7`) and submitting one commit record bio with
     `REQ_OP_WRITE | JBD2_JOURNAL_REQ_FLAGS | REQ_PREFLUSH | REQ_FUA` in
     `journal_submit_commit_record` (`fs/jbd2/commit.c:114-158, 151-155`,
     called at `fs/jbd2/commit.c:808, 901`, `v7.3-rc7`, when
     `journal->j_flags & JBD2_BARRIER` and
     `!jbd2_has_feature_async_commit(journal)`, both true under default
     `ext4` mount options). Because `jbd2_trans_will_send_data_barrier`
     returned by `ext4_fsync_journal` is unused for non-regular files
     (`needs_barrier` stays `false` at `fs/ext4/fsync.c:131, 162, 165-169`,
     `v7.3-rc7`), no extra `blkdev_issue_flush` is sent. For
     `dir_fd_1 .. dir_fd_{N-1}`, `__jbd2_journal_force_commit` sees
     `!journal->j_running_transaction` (`fs/jbd2/journal.c:512`, `v7.3-rc7`)
     and returns `0` immediately. Result: **exact and timing-independent**
     (`1` jbd2 commit, `1` `REQ_PREFLUSH` bio, `1` `REQ_FUA` bio, `0`
     client file data sectors/pages).
   - **XFS**: `xfs_dir_fsync` (`fs/xfs/xfs_file.c:69-79`, `v7.3-rc7`) calls
     `xfs_log_force_inode(ip)` (`fs/xfs/xfs_inode.c:2675-2691`, `v7.3-rc7`),
     which checks `ip->i_itemp` (`fs/xfs/xfs_inode.c:2681-2682`, `v7.3-rc7`),
     reads `seq = iip->ili_commit_seq` under `spin_lock(&iip->ili_lock)`
     (`fs/xfs/xfs_inode.c:2684-2686`, `v7.3-rc7`), returns `0` if `!seq`
     (`fs/xfs/xfs_inode.c:2688-2689`, `v7.3-rc7`), and otherwise calls
     `xfs_log_force_seq(mp, seq, XFS_LOG_SYNC, ...)`
     (`fs/xfs/xfs_log.c:2996-3020`, `v7.3-rc7`). Provided the $N$ directory
     updates during setup stay below the background CIL push threshold
     `XLOG_CIL_SPACE_LIMIT(log)` (`min(l_logsize >> 3, 32 MiB)` at
     `fs/xfs/xfs_log_priv.h:392-393` and `fs/xfs/xfs_log_cil.c:1651`,
     `v7.3-rc7`), all $N$ directory inodes record the same
     `cil->xc_ctx->sequence` in `xfs_inode_item_committing`
     (`fs/xfs/xfs_inode_item.c:897`, `v7.3-rc7`). The first `fsync(dir_fd_0)`
     pushes that CIL sequence in `xlog_cil_force_seq`
     (`fs/xfs/xfs_log_cil.c:1909-1997`, `v7.3-rc7`), queuing
     `xlog_cil_push_work` (`fs/xfs/xfs_log_cil.c:1376-1619, 2018`,
     `v7.3-rc7`) on `xfs-cil/<dev>`. `xlog_cil_set_ctx_write_state` sets
     `XLOG_ICL_NEED_FLUSH` on the start iclog
     (`fs/xfs/xfs_log_cil.c:1064`, `v7.3-rc7`), and `xlog_cil_push_work`
     sets `XLOG_ICL_NEED_FUA` on `ctx->commit_iclog`
     (`fs/xfs/xfs_log_cil.c:1581`, `v7.3-rc7`; plus `XLOG_ICL_NEED_FLUSH`
     if `ctx->start_lsn != ctx->commit_lsn` at
     `fs/xfs/xfs_log_cil.c:1550-1568`, `v7.3-rc7`). `xlog_write_iclog`
     (`fs/xfs/xfs_log.c:1577-1659`, `v7.3-rc7`) sets `REQ_PREFLUSH` and
     `REQ_FUA` on `iclog->ic_bio` (`fs/xfs/xfs_log.c:1619-1626`, `v7.3-rc7`)
     and calls `submit_bio(&iclog->ic_bio)` (`fs/xfs/xfs_log.c:1652`,
     `v7.3-rc7`). When the iclog write completes,
     `xlog_state_do_iclog_callbacks` (`fs/xfs/xfs_log.c:2414-2446`,
     `v7.3-rc7`) runs `xlog_cil_process_committed`
     (`fs/xfs/xfs_log.c:2436`, `v7.3-rc7`) -> `xfs_inode_item_unpin`
     (`fs/xfs/xfs_inode_item.c:721-743`, `v7.3-rc7`), which clears
     `iip->ili_commit_seq = 0` under `spin_lock(&iip->ili_lock)`
     (`fs/xfs/xfs_inode_item.c:736-739`, `v7.3-rc7`) and unpins all $N$
     directory inodes before `xlog_state_clean_iclog` wakes `ic_force_wait`
     (`fs/xfs/xfs_log.c:2325, 2441`, `v7.3-rc7`). Consequently,
     `dir_fd_1 .. dir_fd_{N-1}` see `iip->ili_commit_seq == 0` in
     `xfs_log_force_inode` (`fs/xfs/xfs_inode.c:2684-2689`, `v7.3-rc7`) and
     return `0` without calling `xfs_log_force_seq`. Result: **exact and
     timing-independent** (`1` log force, `1` `REQ_FUA` bio, `1` or `2`
     `REQ_PREFLUSH` bios depending only on whether the CIL checkpoint byte
     size exceeds one iclog buffer, `0` client file data sectors/pages).
   - **btrfs**: `btrfs_sync_file` (`fs/btrfs/file.c:1526-1798`, `v7.3-rc7`)
     on $N$ distinct directories (with default tree-log enabled and no
     unlink or rename that sets `inode->last_unlink_trans >= trans->transid`
     in `btrfs_log_inode` at `fs/btrfs/tree-log.c:7034-7037`, `v7.3-rc7`)
     calls `btrfs_log_dentry_safe` (`fs/btrfs/file.c:1688`,
     `fs/btrfs/tree-log.c:7737-7749`, `v7.3-rc7`) and `btrfs_sync_log`
     (`fs/btrfs/file.c:1726`, `fs/btrfs/tree-log.c:3297-3600`, `v7.3-rc7`)
     for each directory because `btrfs_inode_in_log` sees
     `inode->logged_trans != generation` for every unlogged directory
     (`fs/btrfs/btrfs_inode.h:458-469`, `fs/btrfs/tree-log.c:7629`,
     `v7.3-rc7`). Each `btrfs_sync_log` writes that directory's log tree
     blocks and calls `write_all_supers(trans)` (`fs/btrfs/tree-log.c:3552`,
     `fs/btrfs/disk-io.c:4137-4226`, `v7.3-rc7`), which sees
     `trans->transaction->state < TRANS_STATE_UNBLOCKED` and sets
     `max_mirrors = 1` (`fs/btrfs/disk-io.c:4152-4155`, `v7.3-rc7`), calling
     `barrier_all_devices` -> `write_dev_flush`
     (`fs/btrfs/disk-io.c:4020-4033, 4171`, `v7.3-rc7`, submitting `1`
     `REQ_OP_WRITE | REQ_SYNC | REQ_PREFLUSH` bio) and `write_dev_supers`
     (`fs/btrfs/disk-io.c:3930-3944, 4215`, `v7.3-rc7`, submitting `1`
     primary superblock bio with
     `REQ_OP_WRITE | REQ_SYNC | REQ_META | REQ_PRIO | REQ_FUA`). Result:
     **exact and timing-independent** ($N$ `btrfs:btrfs_sync_log_enter`
     events, $N$ `REQ_PREFLUSH` bios, $N$ `REQ_FUA` bios, `0` full
     transaction commits, `0` client file data sectors/pages). (If instead
     every directory had an unlink/rename so `btrfs_log_dentry_safe` returns
     `BTRFS_LOG_FORCE_COMMIT` at `fs/btrfs/tree-log.c:7035, 7718`, `dir_fd_0`
     calls `btrfs_commit_transaction` at `fs/btrfs/file.c:1774`, advancing
     `fs_info->last_trans_committed` at `fs/btrfs/transaction.c:2634`, and
     `dir_fd_1 .. dir_fd_{N-1}` hit `skip_inode_logging` at
     `fs/btrfs/file.c:1507, 1658`, yielding `1` full commit, `1`
     `REQ_PREFLUSH` bio, and `1` `REQ_FUA` bio.)

2. **`syncfs(backing_fd)` (Strategy B) and Its Two Timing Hazards**:
   `SYSCALL_DEFINE1(syncfs, int, fd)` (`fs/sync.c:148-165`, `v7.3-rc7`) ->
   `sync_filesystem` (`fs/sync.c:30-71`, `v7.3-rc7`) runs six steps:
   (a) `writeback_inodes_sb(sb, WB_REASON_SYNC)` (`fs/sync.c:54`,
   `v7.3-rc7`);
   (b) `sb->s_op->sync_fs(sb, 0)` (`fs/sync.c:56`, `v7.3-rc7`);
   (c) `sync_blockdev_nowait(sb->s_bdev)` (`fs/sync.c:60`, `v7.3-rc7`);
   (d) `sync_inodes_sb(sb)` (`fs/sync.c:64`, `v7.3-rc7`);
   (e) `sb->s_op->sync_fs(sb, 1)` (`fs/sync.c:66`, `v7.3-rc7`);
   (f) `sync_blockdev(sb->s_bdev)` (`fs/sync.c:70`, `v7.3-rc7`).
   (Steps (c) and (f) flush `sb->s_bdev->bd_mapping`, which is empty on `XFS`
   and `btrfs` and holds any unjournaled block-device buffer-cache pages on
   `ext4`.) Two internal kernel races can move bio and commit counts during
   `sync_filesystem` even with all periodic timers disabled:
   - **Hazard 1 (the 100 ms `HZ / 10UL` bailout in `writeback_inodes_sb`)**:
     `writeback_inodes_sb` (`fs/fs-writeback.c:2998-3001`, `v7.3-rc7`) calls
     `__writeback_inodes_sb_nr` (`fs/fs-writeback.c:2949-2969`, `v7.3-rc7`),
     which queues work with `work.sync_mode = WB_SYNC_NONE`
     (`fs/fs-writeback.c:2956`, `v7.3-rc7`) and caps per-inode write chunks
     via `writeback_chunk_size` (`fs/fs-writeback.c:1996-2003`, `v7.3-rc7`).
     In both `writeback_sb_inodes` (`fs/fs-writeback.c:2161-2166`,
     `v7.3-rc7`) and `__writeback_inodes_wb` (`fs/fs-writeback.c:2194-2199`,
     `v7.3-rc7`), once at least one page has been written (`if (total_wrote)`
     / `if (wrote)`), the loop breaks when
     `time_is_before_jiffies(start_time + HZ / 10UL)` (100 ms of guest
     jiffies). Step (d) `sync_inodes_sb` (`fs/sync.c:64`,
     `fs/fs-writeback.c:3025-3056`, `v7.3-rc7`) then writes whatever pages
     remain using `WB_SYNC_ALL` (`nr_to_write = LONG_MAX` per inode at
     `fs/fs-writeback.c:1999-2000`, `v7.3-rc7`). If step (a) crosses 100 ms
     on a slow run, an inode's page writeback is split between step (a) and
     step (d), changing the number of data bios (`count(block_bio_queue)`)
     and, on `ext4`, dirtying block-allocation metadata after step (b)
     already started committing transaction $T_1$.
   - **Hazard 2 (`ext4_sync_fs(sb, 0)` vs `sync_inodes_sb(sb)` race)**:
     On `ext4`, step (b) `ext4_sync_fs(sb, 0)` (`fs/ext4/super.c:6465-6510`,
     `v7.3-rc7`) calls `jbd2_journal_start_commit(sbi->s_journal, &target)`
     (`fs/ext4/super.c:6495`, `v7.3-rc7`), waking `kjournald2` to commit
     $T_1$ asynchronously while step (d) `sync_inodes_sb(sb)` writes and
     waits for data bios. Then step (e) `ext4_sync_fs(sb, 1)`
     (`fs/ext4/super.c:6491-6507`, `v7.3-rc7`) checks
     `jbd2_trans_will_send_data_barrier(sbi->s_journal, target)`
     (`fs/jbd2/journal.c:602-644`, `v7.3-rc7`). If `kjournald2` already
     reached `T_COMMIT_JFLUSH` (`fs/jbd2/journal.c:637`, `v7.3-rc7`) or
     finished committing $T_1$ (`fs/jbd2/journal.c:611`, `v7.3-rc7`) before
     `sync_inodes_sb` returned, `jbd2_trans_will_send_data_barrier` returns
     `0` and `ext4_sync_fs(sb, 1)` issues an extra
     `blkdev_issue_flush(sb->s_bdev)` (`fs/ext4/super.c:6504`, `v7.3-rc7`,
     adding `1` `REQ_PREFLUSH` bio); if `kjournald2` is still before
     `T_COMMIT_JFLUSH`, it returns `1` and no extra flush is sent. In
     addition, when data bio completion converts unwritten extents on
     `sbi->rsv_conversion_wq` (`ext4_end_io_rsv_work` at
     `fs/ext4/page-io.c:293-298`, `v7.3-rc7`, which `ext4_sync_fs` flushes
     at `fs/ext4/super.c:6477`, `v7.3-rc7`), if `kjournald2` already locked
     $T_1$ (`T_LOCKED` at `fs/jbd2/commit.c:468`, `v7.3-rc7`), the
     unwritten-extent conversion opens a second transaction $T_2$ that
     `ext4_sync_fs(sb, 1)` must also commit (`2` jbd2 commits instead of
     `1`). On `XFS`, step (b) `xfs_fs_sync_fs(sb, 0)` returns `0`
     immediately (`if (!wait) return 0;` at `fs/xfs/xfs_super.c:871-872`,
     `v7.3-rc7`), so the log force only starts in step (e)
     `xfs_fs_sync_fs(sb, 1)` after `sync_inodes_sb(sb)` has completed all
     data I/O. On `btrfs`, step (b) `btrfs_sync_fs(sb, 0)` calls
     `filemap_flush(fs_info->btree_inode->i_mapping)` and returns `0`
     (`fs/btrfs/super.c:1011-1013`, `v7.3-rc7`), starting asynchronous
     writeback of any already-dirty `btree_inode` extent buffers, while
     waiting on ordered extents and committing the transaction happen only
     in step (e) `btrfs_sync_fs(sb, 1)` (`fs/btrfs/super.c:1016-1057`,
     `v7.3-rc7`).

### 1.3 Separating Client Data Writeback From Metadata Writes

When a page-cache folio starts and finishes writeback,
`__folio_start_writeback` (`mm/page-writeback.c:2958-3004`, `v7.3-rc7`)
increments the global vmstat counter `NR_WRITTEN`
(`lruvec_stat_add_folio(folio, NR_WRITTEN)` at `mm/page-writeback.c:2984`,
`v7.3-rc7`, exposed as `nr_written` in `/proc/vmstat`) and
`__folio_end_writeback` (`mm/page-writeback.c:2920-2956`, `v7.3-rc7`)
increments the per-BDI `WB_WRITTEN` counter (`wb_stat_mod(wb, WB_WRITTEN, nr)`
at `mm/page-writeback.c:576`, `v7.3-rc7`). However, `/proc/vmstat`
`nr_written` is both system-wide and, on `btrfs`, incremented by metadata
writes: `btrfs` stores extent buffers in `fs_info->btree_inode->i_mapping`
(`btrfs_init_btree_inode` at `fs/btrfs/disk-io.c:3400`, `v7.3-rc7`), and
both `btrfs_sync_log` (`btrfs_write_marked_extents` ->
`filemap_fdatawrite_range` at `fs/btrfs/tree-log.c:3353, 3480-3482` and
`fs/btrfs/transaction.c:1165, 1195`, `v7.3-rc7`) and `btrfs_sync_fs(sb, 0)`
(`filemap_flush(fs_info->btree_inode->i_mapping)` at
`fs/btrfs/super.c:1012`, `v7.3-rc7`) invoke `btree_writepages` ->
`write_one_eb` -> `btrfs_meta_folio_set_writeback`
(`fs/btrfs/extent_io.c:2469, 2604`, `fs/btrfs/subpage.c:757-764, 783-784`,
`v7.3-rc7`), which calls `folio_start_writeback` and increments `nr_written`
for every log-tree or btree extent buffer written.

Two per-device/per-BDI mechanisms in the kernel source cleanly separate
client regular-file data writeback from the sync point's own metadata
writes across `ext4`, `xfs`, and `btrfs`:

1. **`REQ_META` (`'M'` in `rwbs`) on `block:block_bio_queue` filtered to
   `dev == MKDEV(major, minor)`**:
   Every metadata, journal, log, extent-buffer, and superblock write bio on
   all three filesystems sets `REQ_META` (`blk_fill_rwbs` appends `'M'` at
   `kernel/trace/blktrace.c:2212-2213`, `v7.3-rc7`):
   - **ext4 / jbd2**: `JBD2_JOURNAL_REQ_FLAGS` is
     `(REQ_META | REQ_SYNC | REQ_IDLE)` (`include/linux/jbd2.h:1400`,
     `v7.3-rc7`), set on all journal descriptor/metadata blocks
     (`jbd2_journal_commit_transaction` at `fs/jbd2/commit.c:751-753`,
     `v7.3-rc7`) and commit records (`journal_submit_commit_record` at
     `fs/jbd2/commit.c:122, 155`, `v7.3-rc7`).
   - **XFS**: `xlog_write_iclog` initializes `iclog->ic_bio` with
     `REQ_OP_WRITE | REQ_META | REQ_SYNC | REQ_IDLE`
     (`fs/xfs/xfs_log.c:1612-1614`, `v7.3-rc7`), and `xfs_buf_bio_op` sets
     `op | REQ_META` on every `struct xfs_buf` bio
     (`fs/xfs/xfs_buf.c:1268-1282, 1294`, `v7.3-rc7`).
   - **btrfs**: `write_one_eb` allocates every `btree_inode` extent-buffer
     bio with `REQ_OP_WRITE | REQ_META | wbc_to_write_flags(wbc)`
     (`fs/btrfs/extent_io.c:2454-2457`, `v7.3-rc7`), and `write_dev_supers`
     allocates every superblock bio with
     `REQ_OP_WRITE | REQ_SYNC | REQ_META | REQ_PRIO`
     (`fs/btrfs/disk-io.c:3930-3932`, `v7.3-rc7`).
   Conversely, regular-file data writeback bios never set `REQ_META` on any
   of the three filesystems (`io_submit_init_bio` and `ext4_io_submit` at
   `fs/ext4/page-io.c:394-395, 420`; `iomap_alloc_ioend` at
   `fs/iomap/ioend.c:164-166`; `btrfs_writepages`,
   `extent_write_locked_range`, and `alloc_new_bio` at
   `fs/btrfs/extent_io.c:755, 2903, 2967`, `v7.3-rc7`, where
   `wbc_to_write_flags` adds at most `REQ_SYNC` or `REQ_BACKGROUND` at
   `include/linux/writeback.h:93-103`, `v7.3-rc7`). Thus, on
   `dev == MKDEV(major, minor)`, write bios with `'W'` in `rwbs` and `'M'`
   absent (`sectors_data(block_bio_queue)`) count **only** client regular-file
   data writeback (`0` sectors for `N x fsync(dir_fd)` on `ext4` under
   default `data=ordered,delalloc` at `fs/ext4/inode.c:3124-3301` and
   `fs/jbd2/commit.c:234-263, 572`, `0` on `XFS`, and `0` on `btrfs`, vs
   $8P$ 512-byte sectors for $P$ dirty 4 KiB client file pages under
   `syncfs(backing_fd)`), while write bios with both `'W'` and `'M'` in
   `rwbs` (`count_meta(block_bio_queue)`, `sectors_meta(block_bio_queue)`)
   count the sync point's own metadata writes.
2. **Per-inode VFS writeback (`writeback:writeback_single_inode`)**:
   `__writeback_single_inode` (`fs/fs-writeback.c:1801, 1887`,
   `include/trace/events/writeback.h:769-827`, `v7.3-rc7`) emits
   `writeback:writeback_single_inode` with `name` (`bdi_dev_name`), `ino`
   (`inode->i_ino`), and `wrote` (`nr_to_write - wbc->nr_to_write`). During
   `N x fsync(dir_fd)`, `vfs_fsync_range` on `dir_fd` never calls
   `__writeback_single_inode` (and on `btrfs`, `btrfs_sync_log` flushes
   `btree_inode` via `filemap_fdatawrite_range` without
   `__writeback_single_inode`), so `sum(wrote)` on the backing BDI is `0` on
   all three filesystems. During `syncfs(backing_fd)`, `writeback_sb_inodes`
   and `sync_inodes_sb` write all $P$ dirty client file pages through
   `__writeback_single_inode` (`sum(wrote) == P`) regardless of whether
   `writeback_inodes_sb` hits its 100 ms cutoff.

### 1.4 Summary of Candidate Sync-Point Counts

- **`/sys/block/<disk>/stat` (`write I/Os`, `flush I/Os`)**: decided at
  request completion (`block/blk-mq.c:1082-1101`,
  `block/blk-merge.c:932-939`, `block/blk-flush.c:124-133`, `v7.3-rc7`).
  **Moves with load** under both `N x fsync(dir_fd)` and `syncfs` because
  plug merging, scheduler merging, and `blk_insert_flush` coalescing depend
  on in-flight request residency time, and `REQ_FUA` is not counted at all.
- **Client file data sectors / pages written (`sectors_data(block_bio_queue)`
  with `'W'` and no `'M'` in `rwbs`, and `sum(wrote)` at
  `writeback:writeback_single_inode`)**: decided in
  `submit_bio_noacct_nocheck` (`block/blk-core.c:770`, `v7.3-rc7`) and
  `__writeback_single_inode` (`fs/fs-writeback.c:1887`, `v7.3-rc7`).
  **Exact and timing-independent**: `0` client data sectors (`0` pages) for
  `N x fsync(dir_fd)` vs $8P$ 512-byte sectors ($P$ dirty 4 KiB client file
  pages) for `syncfs(backing_fd)` on `ext4`, `xfs`, and `btrfs`.
- **Journal / log / tree-log commits (`jbd2:jbd2_start_commit`,
  `xfs:xfs_log_force`, `btrfs:btrfs_sync_log_enter` and
  `btrfs:btrfs_transaction_commit`)**: decided at `fs/jbd2/commit.c:461`,
  `fs/xfs/xfs_log.c:2826, 3008`, `fs/btrfs/tree-log.c:3316`, and
  `fs/btrfs/transaction.c:2330, 2369, 2425, 2574, 2623, 2640` (`v7.3-rc7`).
  - For `N x fsync(dir_fd)`: **exact** (`ext4` = `1` commit; `xfs` = `1`
    force when the CIL checkpoint is `< XLOG_CIL_SPACE_LIMIT`; `btrfs` = $N$
    tree-log syncs and `0` full commits).
  - For `syncfs(backing_fd)`: **exact** on `xfs` (`1` force) and `btrfs` (`1`
    full commit); on `ext4`, `1` or `2` commits depending on the race between
    `ext4_sync_fs(sb, 0)` and `rsv_conversion_wq` / the 100 ms
    `writeback_inodes_sb` cutoff (`fs/fs-writeback.c:2162, 2195`, `v7.3-rc7`).
- **`REQ_FUA` bios at `block:block_bio_queue` (`rwbs` `'W.*F'`)**: decided at
  `fs/jbd2/commit.c:152`, `fs/xfs/xfs_log.c:1625`, and
  `fs/btrfs/disk-io.c:3944` (`v7.3-rc7`).
  - For `N x fsync(dir_fd)`: **exact** (`ext4` = `1`; `xfs` = `1`; `btrfs` =
    $N$).
  - For `syncfs(backing_fd)`: **exact** on `xfs` (`1`) and `btrfs` (`1`); on
    `ext4`, equals the jbd2 commit count (`1` or `2`).
- **`REQ_PREFLUSH` bios at `block:block_bio_queue` (`rwbs` `'F.*W'`)**:
  decided at `fs/jbd2/commit.c:152`, `fs/xfs/xfs_log.c:1622`,
  `fs/btrfs/disk-io.c:4027`, and `fs/ext4/super.c:6504` (`v7.3-rc7`).
  - For `N x fsync(dir_fd)`: **exact** (`ext4` = `1`; `xfs` = `1`, or `2` if
    the CIL checkpoint spans multiple iclogs; `btrfs` = $N$).
  - For `syncfs(backing_fd)`: **exact** on `xfs` (`1` or `2`) and `btrfs`
    (`1`); on `ext4`, `1`..`3` because `jbd2_trans_will_send_data_barrier`
    (`fs/jbd2/journal.c:602-644`, `v7.3-rc7`) races with `kjournald2`
    reaching `T_COMMIT_JFLUSH` (`fs/ext4/super.c:6501-6504`, `v7.3-rc7`).

---

## 2. Timer-Driven Background Work per Filesystem

Every kernel timer or delayed work item that can submit bios to the backing
block device during the measured window is listed below with its source, how
to defer or disable it before the window, and how the benchmark detects it and
fails the run.

**Why workqueue workers cannot be told apart by `comm` in
`block:block_bio_queue`**: `block:block_bio_queue` records `current->comm` via
`memcpy(__entry->comm, current->comm, TASK_COMM_LEN)`
(`include/trace/events/block.h:413`, `v7.3-rc7`). For a workqueue worker
thread, `create_worker` sets `worker->task->comm` once via `format_worker_id`
(`kernel/workqueue.c:2853-2871`, `v7.3-rc7`) to `"kworker/%d:%d%s"` or
`"kworker/u%d:%d"`. When `process_one_work` dispatches a work item, it records
the workqueue name in `worker->desc` via `set_worker_desc(pwq->wq->name)`
(`kernel/workqueue.c:3327`, `v7.3-rc7`; `wb_workfn` overrides `worker->desc`
to `"flush-%s"` via `set_worker_desc("flush-%s", bdi_dev_name(wb->bdi))` at
`fs/fs-writeback.c:2503`, `v7.3-rc7`) without modifying `current->comm`. The
`-<desc>` suffix appears only in `/proc/<pid>/{comm,stat,status}` where
`proc_task_name` calls `wq_worker_comm` (`fs/proc/array.c:100-119`,
`kernel/workqueue.c:6760-6794`, `v7.3-rc7`). Consequently:
- Dedicated `kthread_run` threads (`ext4lazyinit`, `xfsaild/<dev>`,
  `btrfs-transacti`, `btrfs-cleaner`) have their thread name in `current->comm`
  and are identified directly by the `comm` field of `block:block_bio_queue`.
- Workqueue items (`wb_workfn`, `ext4_discard_work`, `xfs_log_worker`,
  `xfs_reclaim_worker`, `xfs_blockgc_worker`, `xfs_inodegc_worker`,
  `btrfs_discard_workfn`) are identified by `workqueue:workqueue_execute_start`
  (`include/trace/events/workqueue.h:84-101`, emitted in `process_one_work` at
  `kernel/workqueue.c:3395`, `v7.3-rc7`), whose `function` field (`%ps` of
  `work->func`) prints the exact C function symbol, supplemented by subsystem
  tracepoints (`writeback:writeback_start`, `writeback:writeback_pages_written`,
  `xfs:xfs_blockgc_worker`, `xfs:xfs_inodegc_worker`).

### 2.1 VFS / Page-Cache Flusher (`bdi_wq`, `wb_workfn`)

- **Mechanism**: `wb_workfn` (`fs/fs-writeback.c:2495-2534`, initialized via
  `INIT_DELAYED_WORK(&wb->dwork, wb_workfn)` in `wb_init` at
  `mm/backing-dev.c:340`, `v7.3-rc7`) is queued on `bdi_wq` by
  `wb_wakeup_delayed` (`fs/fs-writeback.c:154-163`, `v7.3-rc7`) after
  `msecs_to_jiffies(dirty_writeback_interval * 10)` (`mm/page-writeback.c:102`,
  `v7.3-rc7`, default `500` cs = 5 s). Inside `wb_workfn`, `wb_do_writeback`
  (`fs/fs-writeback.c:2465-2489`, `v7.3-rc7`) drains explicit `wb_writeback_work`
  requests on `wb->work_list`, then calls `wb_check_start_all`
  (`fs/fs-writeback.c:2402-2429`, `v7.3-rc7`), `wb_check_old_data_flush`
  (`fs/fs-writeback.c:2379-2400`, `v7.3-rc7`, which writes inodes dirtied more
  than `dirty_expire_interval` centiseconds ago, `mm/page-writeback.c:109`,
  `v7.3-rc7`, default `3000` cs = 30 s, `fs/fs-writeback.c:2288-2291`), and
  `wb_check_background_flush` (`fs/fs-writeback.c:2367-2377`, `v7.3-rc7`, which
  writes pages when `wb_over_bg_thresh(wb)` is true at
  `mm/page-writeback.c:2166-2180`, `v7.3-rc7`).
- **Defer / disable**: Write `vm.dirty_writeback_centisecs = 0`
  (`dirty_writeback_centisecs_handler` at `mm/page-writeback.c:2202-2222`,
  `v7.3-rc7`), `vm.dirty_expire_centisecs = 360000`,
  `vm.dirty_background_ratio = 90`, and `vm.dirty_ratio = 95`
  (`mm/page-writeback.c:74, 91, 2249-2280`, `v7.3-rc7`). Note what
  `dirty_writeback_interval = 0` does and does not disable:
  `wb_check_old_data_flush` returns `0` immediately when
  `!dirty_writeback_interval` (`fs/fs-writeback.c:2385-2386`, `v7.3-rc7`), and
  the end of `wb_workfn` skips the periodic `wb_wakeup_delayed(wb)` re-arm when
  `!dirty_writeback_interval` (`fs/fs-writeback.c:2528-2529`, `v7.3-rc7`).
  However, when an inode is first dirtied during setup, `__mark_inode_dirty`
  still calls `wb_wakeup_delayed(wb)` (`fs/fs-writeback.c:2695`, `v7.3-rc7`),
  which queues `wb->dwork` with delay `msecs_to_jiffies(0) == 0`
  (`fs/fs-writeback.c:159-161`, `v7.3-rc7`); `wb_workfn` then runs once during
  setup, sees `wb->work_list` empty, `wb_check_old_data_flush == 0`, and
  `wb_over_bg_thresh(wb) == false` (because `dirty_background_ratio = 90`),
  writes `0` pages (`writeback:writeback_pages_written` with `pages == 0` at
  `fs/fs-writeback.c:2523`, `v7.3-rc7`), and does not re-arm `wb->dwork`.
- **Distinguish / fail**: Enable `workqueue:workqueue_execute_start`
  (`include/trace/events/workqueue.h:84-101`, `v7.3-rc7`),
  `writeback:writeback_start` (`include/trace/events/writeback.h:387-431`,
  emitted in `wb_writeback` at `fs/fs-writeback.c:2280`, `v7.3-rc7`, fields
  `name`, `sb_dev`, `nr_pages`, `sync_mode`, `for_kupdate`, `for_background`,
  `reason`), and `writeback:writeback_pages_written`
  (`include/trace/events/writeback.h:435-445`, emitted in `wb_workfn` at
  `fs/fs-writeback.c:2513, 2523`, `v7.3-rc7`, field `pages`). During
  `N x fsync(dir_fd)`, no inode is newly dirtied and no `wb_writeback_work` is
  queued, so any `workqueue:workqueue_execute_start` with
  `function == wb_workfn`, any `writeback:writeback_start` on the backing BDI,
  or any `writeback:writeback_pages_written` with `pages != 0` fails the run.
  During `syncfs(backing_fd)`, `writeback_inodes_sb`
  (`fs/fs-writeback.c:2949-2969, 2998-3001`, `v7.3-rc7`) and `sync_inodes_sb`
  (`fs/fs-writeback.c:3028-3069`, `v7.3-rc7`) queue work with `reason = "sync"`
  (`WB_REASON_SYNC`, `include/trace/events/writeback.h:39-48`, `v7.3-rc7`), so
  any `writeback:writeback_start` on the backing BDI with `reason != "sync"`
  fails the run.

### 2.2 ext4 and jbd2

1. **`j_commit_timer` (`kjournald2`)**:
   - **Mechanism**: When a transaction is allocated, `jbd2_get_transaction`
     (`fs/jbd2/transaction.c:87, 97-98`, `v7.3-rc7`) sets
     `transaction->t_expires = jiffies + journal->j_commit_interval` and
     calls `add_timer(&journal->j_commit_timer)`.
     Expiry runs `commit_timeout` (`fs/jbd2/journal.c:134-139`, `v7.3-rc7`),
     waking `kjournald2` (`fs/jbd2/journal.c:222-246`, `v7.3-rc7`, default
     `JBD2_DEFAULT_MAX_COMMIT_AGE = 5` s at `include/linux/jbd2.h:48` and
     `fs/jbd2/journal.c:1557`, `v7.3-rc7`).
   - **Defer**: Mount with `-o commit=3600` (`Opt_commit` in
     `fs/ext4/super.c:2270-2282`, `v7.3-rc7`, multiplied by `HZ` at
     `fs/ext4/super.c:2281` and assigned to `journal->j_commit_interval` in
     `ext4_init_journal_params` at `fs/ext4/super.c:5900`, `v7.3-rc7`).
   - **Distinguish / fail**: Because `kjournald2` also executes synchronous
     commits requested by `fsync` and `syncfs`, `comm == "jbd2/..."` in
     `block:block_bio_queue` does not distinguish timer-driven from
     call-driven commits. Instead, check that `jbd2:jbd2_start_commit`
     (`fs/jbd2/commit.c:461`, `v7.3-rc7`) never fires between the end of
     setup and the start of the sync-point call, and fires exactly `1` time
     during `N x fsync(dir_fd)`.
2. **`ext4lazyinit` (`ext4_lazyinit_thread`)**:
   - **Mechanism**: After mount, `ext4_lazyinit_thread`
     (`fs/ext4/super.c:3847-3952`, dedicated kthread created via
     `kthread_run(ext4_lazyinit_thread, ..., "ext4lazyinit")` at
     `fs/ext4/super.c:3970-3971`, `v7.3-rc7`) wakes on timer
     `elr->lr_next_sched` (`fs/ext4/super.c:3802, 3917-3925`, `v7.3-rc7`) to
     prefetch block bitmaps (`ext4_run_li_request` at
     `fs/ext4/super.c:3762-3777`, `v7.3-rc7`) and zero uninitialized inode
     tables (`ext4_init_inode_table` at `fs/ext4/super.c:3795-3796`,
     `v7.3-rc7`).
   - **Disable**: Format with
     `mkfs.ext4 -E lazy_itable_init=0,lazy_journal_init=0` and mount with
     `-o noinit_itable,no_prefetch_block_bitmaps` (`Opt_noinit_itable` and
     `Opt_no_prefetch_block_bitmaps` in
     `fs/ext4/super.c:1851, 1866-1867, 1932, 1960-1961, 4076-4077`,
     `v7.3-rc7`).
   - **Distinguish / fail**: Because `"ext4lazyinit"` is a dedicated kthread,
     any bio in `block:block_bio_queue` with `comm == "ext4lazyinit"` fails the
     run.
3. **`sbi->s_discard_work` (`ext4_discard_work`)**:
   - **Mechanism**: `INIT_WORK(&sbi->s_discard_work, ext4_discard_work)`
     (`fs/ext4/mballoc.c:3643-3691, 3784`, `v7.3-rc7`) is scheduled on
     `system_unbound_wq` by `ext4_try_to_trim_range` and
     `ext4_process_freed_data` (`fs/ext4/mballoc.c:4033-4039, 6926-6930`,
     `v7.3-rc7`) to issue async discard bios when blocks are freed or
     `FITRIM` runs.
   - **Disable / fail**: Mount with `-o nodiscard` (also the default when
     `Opt_discard` is omitted at `fs/ext4/super.c:1847, 1910-1911`, `v7.3-rc7`),
     and fail closed if `workqueue:workqueue_execute_start` fires with
     `function == ext4_discard_work`.
4. **`s_sb_upd_work` (`update_super_work`)**:
   - **Mechanism**: `INIT_DELAYED_WORK(&sbi->s_sb_upd_work, update_super_work)`
     (`fs/ext4/super.c:5463`, `v7.3-rc7`) is scheduled only on filesystem
     error/state updates (`fs/ext4/super.c:709-715, 723`, `v7.3-rc7`). Fail
     closed if `workqueue:workqueue_execute_start` fires with
     `function == update_super_work`.

### 2.3 XFS

In Alpine's `linux-virt` kernel (`third_party/linux/README.md`), `xfs` is a
loadable module (`xfs.ko`), and the `fs.xfs.*` sysctl table is registered by
`xfs_sysctl_register` from `init_xfs_fs` when the module loads
(`fs/xfs/xfs_sysctl.c:185-191`, `fs/xfs/xfs_super.c:2674`, `v7.3-rc7`). The
benchmark harness must therefore load the `xfs` module before writing
`fs.xfs.*` sysctls, and write `fs.xfs.*` sysctls before mounting XFS.

1. **`xfsaild` (`xfsaild/<dev>`)**:
   - **Mechanism**: `xfsaild` (`fs/xfs/xfs_trans_ail.c:654-729`, dedicated
     kthread created via `kthread_run(xfsaild, ailp, "xfsaild/%s", ...)` at
     `fs/xfs/xfs_trans_ail.c:961-962`, `v7.3-rc7`) calls `xfsaild_push`
     (`fs/xfs/xfs_trans_ail.c:536-652`, `v7.3-rc7`) to write dirty metadata
     buffers whose LSN is `<= ailp->ail_target` via
     `xfs_buf_delwri_submit_nowait(&ailp->ail_buf_list)`
     (`fs/xfs/xfs_trans_ail.c:620`, `fs/xfs/xfs_buf.c:1982-2009`,
     `v7.3-rc7`) and sleeps for hardcoded `20` ms or `50` ms timers
     (`schedule_timeout(msecs_to_jiffies(tout))` at
     `fs/xfs/xfs_trans_ail.c:629, 642, 718`, `v7.3-rc7`; no sysctl). If it
     encounters pinned items on a retry pass (`ailp->ail_log_flush`), it
     calls `xlog_cil_flush(mp->m_log)` (`fs/xfs/xfs_trans_ail.c:564`,
     `v7.3-rc7`)!
   - **When is `ailp->ail_target` non-zero?** When committed items first
     enter an empty AIL, `xfs_trans_ail_update_bulk` wakes `xfsaild`
     (`if (!mlip) wake_up_process(ailp->ail_task)` at
     `fs/xfs/xfs_trans_ail.c:873-875`, `v7.3-rc7`). At the start of each
     pass, `xfsaild_push` updates `ailp->ail_target` via
     `xfs_ail_calc_push_target(ailp)` (`fs/xfs/xfs_trans_ail.c:406-466, 568`,
     `v7.3-rc7`). If `XFS_AIL_OPSTATE_PUSH_ALL` is not set (only set by
     `xfs_ail_push_all` in `xfs_log_worker` at `fs/xfs/xfs_log.c:1318` or
     `xfs_ail_push_all_sync` at `fs/xfs/xfs_log.c:983, 1184`, `v7.3-rc7`)
     and free log space is at least 75% (`free_bytes >= log->l_logsize >> 2`
     at `fs/xfs/xfs_trans_ail.c:447-448`, `v7.3-rc7`),
     `xfs_ail_calc_push_target` returns the previous `ailp->ail_target`. On
     a fresh mount where `xfs_log_worker` has never run and log usage is
     `< 25%` of `l_logsize`, `ailp->ail_target` remains `0`, so
     `xfsaild_push` exits the loop immediately
     (`XFS_LSN_CMP(lip->li_lsn, ailp->ail_target) <= 0` is false at
     `fs/xfs/xfs_trans_ail.c:582`, `v7.3-rc7`) without submitting any bios!
     If `ailp->ail_target` was raised (either because `xfs_log_worker` ran,
     or `xfs_ail_push_all_sync` ran during a prior `xfs_log_quiesce`, or
     dirty metadata exceeded 25% of the log), `xfsaild` pushes AIL items on
     its 20/50 ms loop.
   - **Defer / prevent**: Load `xfs` and set
     `fs.xfs.xfssyncd_centisecs = 720000` **before mounting** XFS
     (`fs/xfs/xfs_sysctl.c:90-97`, `v7.3-rc7`) so `xfs_log_worker` never calls
     `xfs_ail_push_all(mp->m_ail)` (`fs/xfs/xfs_log.c:1318`, `v7.3-rc7`), and
     size the XFS log (`mkfs.xfs -l size=256m`) so dirty metadata stays below
     25% of `l_logsize` (`fs/xfs/xfs_trans_ail.c:447`, `v7.3-rc7`) and below
     `XLOG_CIL_SPACE_LIMIT(log)` (`fs/xfs/xfs_log_priv.h:392-393`, `v7.3-rc7`).
   - **Distinguish / fail**: Because `xfsaild/<dev>` is a dedicated kthread,
     every metadata buffer bio submitted by `xfsaild` has
     `comm == "xfsaild/<dev>"` in `block:block_bio_queue` (`xfs_buf_submit_bio`
     at `fs/xfs/xfs_buf.c:1285-1321`, `v7.3-rc7` runs in `xfsaild`'s task
     context). Neither `xfs_dir_fsync` nor `xfs_fs_sync_fs` waits on `xfsaild`.
     Any bio with `comm` matching `xfsaild/*` fails the run.
2. **`mp->m_log->l_work` (`xfs_log_worker` on `xfs-sync/<dev>`)**:
   - **Mechanism**: Delayed work (`INIT_DELAYED_WORK(&log->l_work, xfs_log_worker)`
     at `fs/xfs/xfs_log.c:1525`, `v7.3-rc7`) queued by `xfs_log_work_queue`
     (`fs/xfs/xfs_log.c:1257-1263`, `v7.3-rc7`) every
     `msecs_to_jiffies(xfs_syncd_centisecs * 10)` (default `3000` cs = 30 s,
     `fs/xfs/xfs_globals.c:19`, `v7.3-rc7`). `xfs_log_worker`
     (`fs/xfs/xfs_log.c:1291-1322`, `v7.3-rc7`) calls `xfs_ail_push_all`
     (`fs/xfs/xfs_log.c:1318`, `v7.3-rc7`), forces the log if newly idle,
     and queues log covering (`xlog_covered_state`).
   - **Defer**: Set `fs.xfs.xfssyncd_centisecs = 720000` (`7200` s max at
     `fs/xfs/xfs_sysctl.c:90-97` and `fs/xfs/xfs_globals.c:19`, `v7.3-rc7`)
     after loading `xfs` and **before** mounting XFS (so the initial
     `xfs_log_work_queue(mp)` at mount uses 7200 s).
   - **Distinguish / fail**: Fail closed if `workqueue:workqueue_execute_start`
     fires with `function == xfs_log_worker`.
3. **`mp->m_reclaim_work` (`xfs_reclaim_worker` on `xfs-reclaim/<dev>`) and
   `pag_blockgc_work` (`xfs_blockgc_worker` on `xfs-blockgc/<dev>`)**:
   - **Mechanism**: `xfs_reclaim_work_queue` (`fs/xfs/xfs_icache.c:202-212`,
     `v7.3-rc7`) arms `m_reclaim_work`
     (`INIT_DELAYED_WORK(&mp->m_reclaim_work, xfs_reclaim_worker)` at
     `fs/xfs/xfs_super.c:2356`, `v7.3-rc7`) for `xfs_syncd_centisecs / 6 * 10`
     ms (5 s default; 1200 s when `xfssyncd_centisecs = 720000`), and
     `xfs_blockgc_queue` (`fs/xfs/xfs_icache.c:219-232`, `v7.3-rc7`) arms
     `pag_blockgc_work`
     (`INIT_DELAYED_WORK(&pag->pag_blockgc_work, xfs_blockgc_worker)` at
     `fs/xfs/libxfs/xfs_ag.c:437`, `v7.3-rc7`) for `xfs_blockgc_secs` s
     (default 300 s, max 86400 s via `fs.xfs.speculative_prealloc_lifetime` at
     `fs/xfs/xfs_sysctl.c:162-169`, `v7.3-rc7`).
   - **Defer / fail**: Setting `fs.xfs.xfssyncd_centisecs = 720000` and
     `fs.xfs.speculative_prealloc_lifetime = 86400` before mount defers both to
     20 min and 24 h. Fail closed if `workqueue:workqueue_execute_start` fires
     with `function == xfs_reclaim_worker` or `function == xfs_blockgc_worker`
     (or if `xfs:xfs_blockgc_worker` fires at `fs/xfs/xfs_icache.c:1566`,
     `fs/xfs/xfs_trace.h:568`, `v7.3-rc7`).
4. **`mp->m_inodegc_wq` (`xfs_inodegc_worker` on `xfs-inodegc/<dev>`)**:
   - **Mechanism**: Per-CPU delayed work
     `INIT_DELAYED_WORK(&gc->work, xfs_inodegc_worker)`
     (`fs/xfs/xfs_icache.c:1952-1997, 2408`, workqueue allocated at
     `fs/xfs/xfs_super.c:2313-2317`, `v7.3-rc7`) is queued by
     `xfs_inodegc_queue` (`fs/xfs/xfs_icache.c:2174-2226`, `v7.3-rc7`) when an
     inode evicted from the VFS cache needs on-disk inactivation (e.g., an
     unlinked inode with `i_nlink == 0`, `xfs_inode_needs_inactive` at
     `fs/xfs/xfs_icache.c:2079-2104`, `v7.3-rc7`).
   - **Prevent / fail**: The benchmark setup and sync-point window only create
     and dirty directories and files without unlinking inodes, so
     `xfs_inodegc_worker` is never queued. Even so, the harness checks both
     `workqueue:workqueue_execute_start` (`function == xfs_inodegc_worker`) and
     `xfs:xfs_inodegc_worker` (`fs/xfs/xfs_icache.c:1984`,
     `fs/xfs/xfs_trace.h:512-526`, `v7.3-rc7`) and fails closed if either fires.
5. **Background CIL push (`xlog_cil_push_work` on `xfs-cil/<dev>`)**:
   - **Mechanism**: Not a timer, but triggered during transaction commit when
     `atomic_read(&cil->xc_ctx->space_used) >= XLOG_CIL_SPACE_LIMIT(log)`
     (`xlog_cil_push_background` at `fs/xfs/xfs_log_cil.c:1651`, queuing
     `cil->xc_push_work` with `xlog_cil_push_work` at
     `fs/xfs/xfs_log_cil.c:1303, 1897`, `v7.3-rc7`).
   - **Prevent / fail**: Format with a 256 MiB log (`mkfs.xfs -l size=256m`, so
     `XLOG_CIL_SPACE_LIMIT = 32` MiB at `fs/xfs/xfs_log_priv.h:392-393`,
     `v7.3-rc7`). Because the exact CIL byte footprint of $N = 10{,}000$
     directory updates depends on the directory block and inode log-item sizes,
     the harness does not assume it stays below 32 MiB; instead, it checks
     during the setup phase (before the sync-point window starts) that
     `count(xfs:xlog_iclog_write) == 0` (`fs/xfs/xfs_log.c:1592`,
     `fs/xfs/xfs_trace.h:4948-5000`, `v7.3-rc7`) and fails closed if any
     background CIL push fired before the window.

### 2.4 btrfs

1. **`btrfs-transaction` (`transaction_kthread`) and `btrfs-cleaner`
   (`cleaner_kthread`)**:
   - **Mechanism**: `transaction_kthread` (`fs/btrfs/disk-io.c:1531-1591`,
     dedicated kthread created via
     `kthread_run(transaction_kthread, fs_info, "btrfs-transaction")` at
     `fs/btrfs/disk-io.c:1866-1867`, truncated to 15-char
     `current->comm == "btrfs-transacti"`, `v7.3-rc7`) wakes every
     `secs_to_jiffies(fs_info->commit_interval)`
     (`fs/btrfs/disk-io.c:1544, 1588`, `v7.3-rc7`, default
     `BTRFS_DEFAULT_COMMIT_INTERVAL = 30` s at `fs/btrfs/fs.h:350` and
     `fs/btrfs/disk-io.c:1900`, `v7.3-rc7`) and commits
     `fs_info->running_transaction` when
     `ktime_get_seconds() - cur->start_time >= fs_info->commit_interval`
     (`fs/btrfs/disk-io.c:1554-1575`, `v7.3-rc7`). It also wakes
     `btrfs-cleaner` (`kthread_run(cleaner_kthread, fs_info, "btrfs-cleaner")`
     at `fs/btrfs/disk-io.c:1860`, `wake_up_process(fs_info->cleaner_kthread)`
     at `fs/btrfs/disk-io.c:1580`, `v7.3-rc7`).
   - **Defer**: Mount with `-o commit=3600` (`Opt_commit_interval` in
     `fs/btrfs/super.c:221, 578-586`, `v7.3-rc7`).
   - **Distinguish / fail**: Because both are dedicated kthreads, any bio in
     `block:block_bio_queue` with `comm == "btrfs-transacti"` or
     `comm == "btrfs-cleaner"`, or any `btrfs:btrfs_transaction_commit`
     (`fs/btrfs/transaction.c:2623`, `include/trace/events/btrfs.h:228-249`,
     `v7.3-rc7`) during `N x fsync(dir_fd)`, fails the run.
2. **Async discard (`fs_info->discard_ctl.work`, `btrfs_discard_workfn`)**:
   - **Mechanism**: `set_device_specific_options`
     (`fs/btrfs/super.c:785-790`, `v7.3-rc7`) auto-enables
     `BTRFS_MOUNT_DISCARD_ASYNC` when the block device supports discard, queuing
     `INIT_DELAYED_WORK(&discard_ctl->work, btrfs_discard_workfn)` on
     `discard_ctl->discard_workers` (`fs/btrfs/discard.c:518, 805, 813-816`,
     `v7.3-rc7`).
   - **Disable / fail**: Mount with `-o nodiscard` (`Opt_discard` at
     `fs/btrfs/super.c:230, 486-491`, `v7.3-rc7`), and fail closed if
     `workqueue:workqueue_execute_start` fires with
     `function == btrfs_discard_workfn`.

---

## 3. Would QEMU `-icount` (and Record/Replay) Make TCG Runs Deterministic?

1. **`-icount shift=N,sleep=off` with `-rtc clock=vm` makes guest timers a
   deterministic function of instruction count and guest idle points, but
   does NOT make host block I/O completion deterministic**:
   - In TCG mode (`accel/tcg/icount-common.c:47, 143-159`, QEMU `v11.0.3`),
     `-icount shift=N` advances `QEMU_CLOCK_VIRTUAL` by $2^N$ ns per
     executed guest instruction (`icount_to_ns` at
     `accel/tcg/icount-common.c:156-159`, `qemu-options.hx:5238-5250`, QEMU
     `v11.0.3`). With `-rtc clock=vm` (`qemu-options.hx:5226-5230`, QEMU
     `v11.0.3`) and `sleep=off` (`qemu-options.hx:5257-5265`,
     `icount_configure` at `accel/tcg/icount-common.c:421`, QEMU `v11.0.3`),
     whenever all vCPUs are idle (`all_cpu_threads_idle()` at
     `accel/tcg/icount-common.c:308`, QEMU `v11.0.3`),
     `icount_start_warp_timer` (`accel/tcg/icount-common.c:292-391`, specifically
     the `if (!icount_sleep)` branch at `accel/tcg/icount-common.c:353-367`,
     QEMU `v11.0.3`) immediately warps `timers_state.qemu_icount_bias` to the
     next `QEMU_CLOCK_VIRTUAL` timer deadline without waiting for host real
     time (`QEMU_CLOCK_VIRTUAL_RT`).
   - However, as QEMU's record/replay documentation (`docs/devel/replay.rst`,
     lines 9-75 and 158-180, QEMU `v11.0.3`) explains, disk read/write/flush
     requests execute asynchronously in the host block layer and notify the
     guest via bottom halves (`QEMUBH`) when the QEMU main loop acquires the
     BQL. When record/replay is not active (`replay_mode == REPLAY_MODE_NONE`),
     bottom-half scheduling functions (`replay_bh_schedule_event` and
     `replay_bh_schedule_oneshot_event` at `replay/replay-events.c:125-144`,
     QEMU `v11.0.3`) call `qemu_bh_schedule` / `aio_bh_schedule_oneshot`
     directly at whatever guest instruction count the vCPU has reached when the
     host OS finishes the I/O. Worse, with `sleep=off`, while the guest vCPU is
     idle waiting for a host `preadv`/`pwritev`/`fdatasync` to return,
     `icount_start_warp_timer` (`accel/tcg/icount-common.c:353-367`, QEMU
     `v11.0.3`) immediately warps `QEMU_CLOCK_VIRTUAL` forward to every pending
     guest timer deadline (`j_commit_timer`, `xfsaild`, `wb->dwork`), causing
     guest timers to fire *while waiting on host I/O*. With `sleep=on` (the
     default, `qemu-options.hx:5263`, `accel/tcg/icount-common.c:47, 421`, QEMU
     `v11.0.3`), idle warping arms `timers_state.icount_warp_timer` on
     `QEMU_CLOCK_VIRTUAL_RT`
     (`accel/tcg/icount-common.c:252-273, 368-387, 393-416`, QEMU `v11.0.3`),
     which is host real time (`docs/devel/replay.rst`, lines 103-116, QEMU
     `v11.0.3`), so host I/O latency still determines how far the guest clock
     advances during every I/O wait.

2. **`-icount ...,rr=record|replay,rrfile=<file>` with `blkreplay` only
   makes a *replay* of a previously recorded trace deterministic, not the
   recording itself**:
   - Wrapping the drive in `-drive driver=blkreplay,...`
     (`docs/devel/replay.rst`, lines 158-180, QEMU `v11.0.3`;
     `block/blkreplay.c:54-129, 143-160`, QEMU `v11.0.3`) intercepts
     `bdrv_co_preadv`, `bdrv_co_pwritev`, `bdrv_co_pwrite_zeroes`,
     `bdrv_co_pdiscard`, and `bdrv_co_flush` (`blkreplay_co_preadv`,
     `blkreplay_co_pwritev`, `blkreplay_co_pwrite_zeroes`,
     `blkreplay_co_pdiscard`, `blkreplay_co_flush` at
     `block/blkreplay.c:72-129`, QEMU `v11.0.3`), queues
     `REPLAY_ASYNC_EVENT_BLOCK` via `block_request_create` ->
     `replay_block_event` (`block/blkreplay.c:62-70`,
     `replay/replay-events.c:156-163`, QEMU `v11.0.3`), and yields the
     coroutine until `replay_save_events` (in `rr=record`) or
     `replay_read_events` (in `rr=replay`) wakes `blkreplay_bh_cb`
     (`block/blkreplay.c:54-60`, `replay/replay-events.c:200-210, 272-287`,
     QEMU `v11.0.3`).
   - During `rr=record`, the instruction count written into `rrfile` before
     each `REPLAY_ASYNC_EVENT_BLOCK` (`replay_checkpoint` and
     `replay_async_events` at `replay/replay.c:274-316`, QEMU `v11.0.3`) is
     still determined by when the host completes the I/O and when the main
     thread acquires the replay lock (`docs/devel/replay.rst`, lines 62-75 and
     158-180, QEMU `v11.0.3`). A benchmark run of new code must execute live
     (not replay a stale `rrfile`), so `rr=record|replay` does not remove
     host-load dependence from fresh benchmark runs.

3. **Costs of `-icount` (and `rr`)**:
   - **No KVM**: `-icount` is TCG-only (`accel/tcg/icount-common.c:418-492`,
     QEMU `v11.0.3`).
   - **Single vCPU / no MTTCG**: `tcg_init_machine` disables MTTCG when
     `icount_enabled()` (`accel/tcg/tcg-all.c:127-132`, QEMU `v11.0.3`), and
     `tcg_set_thread` rejects `thread=multi`
     (`"No MTTCG when icount is enabled"` at `accel/tcg/tcg-all.c:183-185`,
     QEMU `v11.0.3`), forcing single-threaded round-robin TCG
     (`rr_start_vcpu_thread` at `accel/tcg/tcg-accel-ops.c:209-216`, QEMU
     `v11.0.3`).
   - **Per-TB instrumentation and BQL/replay lock serialization**:
     `tcg_cpu_init_cflags` sets `CF_USE_ICOUNT` (`accel/tcg/tcg-accel-ops.c:68`,
     QEMU `v11.0.3`), causing `gen_tb_start` and `gen_tb_end`
     (`accel/tcg/translator.c:43-104`, QEMU `v11.0.3`) to emit per-TB
     `icount_decr.u32` load, subtraction, conditional exit branch, and
     `icount_decr.u16.low` store (which `icount_get_executed` and
     `icount_update_locked` read at `accel/tcg/icount-common.c:73-91`, QEMU
     `v11.0.3`), and `qemu-options.hx:5251-5255` (QEMU `v11.0.3`) notes that
     instruction counts have little or no correlation with actual CPU
     performance.

---

## 4. Recommended Measurement and Fail-Closed Checks for `25.28f.1`

Run under normal KVM (`/dev/kvm`), defer all periodic timers before setup,
and decide on **exact, submission-time and filesystem-level counts** captured
inside the guest around the sync-point window:

### 4.1 Pre-Window Setup (Defer Timers Before Mounting)

1. Load `xfs` (so `init_xfs_fs` registers `fs.xfs.*` via `xfs_sysctl_register`
   at `fs/xfs/xfs_super.c:2674`, `fs/xfs/xfs_sysctl.c:185-191`, `v7.3-rc7`,
   `third_party/linux/README.md`) and set sysctls **before** formatting and
   mounting the backing device:
   - `vm.dirty_writeback_centisecs = 0`
     (`mm/page-writeback.c:2202-2222, 2267-2272`,
     `fs/fs-writeback.c:2385-2386, 2528-2529`, `v7.3-rc7`)
   - `vm.dirty_expire_centisecs = 360000` (`mm/page-writeback.c:2274-2280`,
     `v7.3-rc7`)
   - `vm.dirty_background_ratio = 90`, `vm.dirty_ratio = 95`
     (`mm/page-writeback.c:74, 91, 2249-2265`, `v7.3-rc7`)
   - `fs.xfs.xfssyncd_centisecs = 720000` and
     `fs.xfs.speculative_prealloc_lifetime = 86400`
     (`fs/xfs/xfs_sysctl.c:90-97, 162-169`, `v7.3-rc7`)
2. Format and mount the backing filesystem with background workers disabled:
   - **`ext4`**: `mkfs.ext4 -E lazy_itable_init=0,lazy_journal_init=0`,
     mount `-o commit=3600,noinit_itable,no_prefetch_block_bitmaps,nodiscard`
     (`fs/ext4/super.c:1847, 1910-1911, 2270-2282, 4076-4077`, `v7.3-rc7`).
   - **`xfs`**: `mkfs.xfs -l size=256m` (sizing `XLOG_CIL_SPACE_LIMIT = 32` MiB
     at `fs/xfs/xfs_log_priv.h:392-393` and the 25% `l_logsize` threshold to
     64 MiB at `fs/xfs/xfs_trans_ail.c:447`, `v7.3-rc7`).
   - **`btrfs`**: mount `-o commit=3600,nodiscard`
     (`fs/btrfs/super.c:486-491, 578-586`, `v7.3-rc7`).
3. Create the baseline directories, call `syncfs` once to start from a clean
   mounted state, then perform the $N \in \{1, 100, 10000\}$ directory
   mutations and write the $P$ dirty client file pages (e.g., $P = 1024$
   pages = 4 MiB) without syncing.

### 4.2 What to Capture in the Guest (Deciding Counts)

Using tracefs (`test/qemu/guest/tracefs.h:Tracefs`, following
`test/qemu/guest/flight_recorder.cc:SetUpInstance`), enable
`block:block_bio_queue` (filtered to `dev == MKDEV(major, minor)`),
`writeback:writeback_single_inode`, `writeback:writeback_start`,
`writeback:writeback_pages_written`, `workqueue:workqueue_execute_start`, and
the per-filesystem commit/worker events around the sync-point call:

1. **Client regular-file data written back vs sync-point metadata writes
   (`sectors_data(block_bio_queue)` with `'W'` and without `'M'` in `rwbs`,
   `sum(wrote)` from `writeback:writeback_single_inode`, and
   `sectors_meta(block_bio_queue)` with `'W'` and `'M'` in `rwbs`)**:
   - Every metadata bio submitted by `ext4`/`jbd2`, `xfs`, and `btrfs` during a
     sync point carries `REQ_META` (`'M'` in `rwbs`, `kernel/trace/blktrace.c:2185`,
     `v7.3-rc7`), whereas regular-file data writeback (`iomap_add_to_ioend` at
     `fs/iomap/buffered-io.c:1671`, `ext4_bio_write_folio` at
     `fs/ext4/page-io.c:414, 560`, `btrfs_submit_bbio` for data inodes at
     `fs/btrfs/bio.c:773-774`, `v7.3-rc7`) submits `REQ_OP_WRITE` bios without
     `REQ_META`.
   - Unlike `/proc/vmstat` `nr_written` (which is global across all devices and
     increments on `btrfs` `btree_inode` metadata extent buffers in
     `folio_end_writeback` at `mm/page-writeback.c:2984`, `v7.3-rc7`), both
     `sectors_data(block_bio_queue)` (`dev == MKDEV(major, minor)`, `'W'` in
     `rwbs` and `'M'` not in `rwbs`) and `sum(wrote)` in
     `writeback:writeback_single_inode` (`include/trace/events/writeback.h:769-827`,
     `fs/fs-writeback.c:1887`, `v7.3-rc7`) on the backing BDI are **exact `0`**
     for `N x fsync(dir_fd)` and **exact $8P$ sectors / $P$ pages** for
     `syncfs(backing_fd)` on all three filesystems (`ext4`, `xfs`, `btrfs`).
2. **Durability barrier bios submitted (`block:block_bio_queue` with
   `rwbs` containing `'F'` before `'W'` for `REQ_PREFLUSH` and `'F'` after
   `'W'` for `REQ_FUA`, plus `count_meta` and `sectors_meta` from
   `block:block_bio_queue`)**:
   - Captures every `submit_bio` before plug merging, scheduler merging, or
     `blk_insert_flush` coalescing (`block/blk-core.c:770`,
     `kernel/trace/blktrace.c:2155-2207`, `v7.3-rc7`).
   - For `N x fsync(dir_fd)`, `REQ_PREFLUSH` and `REQ_FUA` counts are exact
     (`1`/`1` on `ext4`, `1`..`2`/`1` on `xfs`, $N$/$N$ on `btrfs`).
3. **Filesystem journal / log / tree-log commits**:
   - **`ext4`**: count of `jbd2:jbd2_start_commit`
     (`include/trace/events/jbd2.h:34-62`, `v7.3-rc7`).
   - **`xfs`**: count of `xfs:xfs_log_force`
     (`fs/xfs/xfs_trace.h:1634-1650`, `v7.3-rc7`) and `xfs:xlog_iclog_write`
     (`fs/xfs/xfs_trace.h:4948-5000`, `v7.3-rc7`).
   - **`btrfs`**: count of `btrfs:btrfs_sync_log_enter`
     (`include/trace/events/btrfs.h:1588-1629`, `v7.3-rc7`) and
     `btrfs:btrfs_transaction_commit`
     (`include/trace/events/btrfs.h:228-249`, `v7.3-rc7`).

### 4.3 Fail-Closed Checks That Detect Timer-Driven or Split Work

The guest harness must fail the run (never report a skewed count) if any of
the following holds:

1. **Buffer overflow**: any per-CPU tracefs `per_cpu/cpu*/stats` shows
   `overrun > 0`, `commit_overrun > 0`, or `dropped_events > 0`
   (`test/qemu/guest/flight_reader.h:ParseFlightCpuStats`).
2. **Pre-sync leakage during setup**: between dirtying the $N$ directories +
   $P$ client file pages and starting the sync-point window, any
   `block:block_bio_queue` write bio on `dev == MKDEV(major, minor)`,
   `jbd2:jbd2_start_commit`, `xfs:xlog_iclog_write` (which also catches any
   background CIL push if $N = 10{,}000$ directory updates reached
   `XLOG_CIL_SPACE_LIMIT` at `fs/xfs/xfs_log_cil.c:1651`, `v7.3-rc7`),
   `btrfs:btrfs_transaction_commit`, or `writeback:writeback_single_inode`
   (`wrote > 0`) occurs on the backing device.
3. **Forbidden background kthreads or workqueue items during the sync-point
   window**:
   - Any `block:block_bio_queue` event on `dev == MKDEV(major, minor)` with
     `comm` matching the dedicated kthreads `ext4lazyinit`, `xfsaild/*`,
     `btrfs-transacti`, or `btrfs-cleaner`.
   - Any `workqueue:workqueue_execute_start` event with `function` matching
     `ext4_discard_work`, `update_super_work`, `xfs_log_worker`,
     `xfs_reclaim_worker`, `xfs_blockgc_worker`, `xfs_inodegc_worker`, or
     `btrfs_discard_workfn`, or any `xfs:xfs_blockgc_worker` or
     `xfs:xfs_inodegc_worker` event on `dev == MKDEV(major, minor)`.
   - During `N x fsync(dir_fd)`, any `workqueue:workqueue_execute_start` with
     `function == wb_workfn`, any `writeback:writeback_start` on the backing
     BDI, any `writeback:writeback_pages_written` with `pages != 0`, any
     `writeback:writeback_single_inode` on the backing BDI with `wrote != 0`,
     or `sectors_data(block_bio_queue) != 0` (`'W'` without `'M'` in `rwbs`).
   - During `syncfs(backing_fd)`, any `writeback:writeback_start` event on the
     backing BDI whose `reason` is not `"sync"`
     (`include/trace/events/writeback.h:387-431`, `v7.3-rc7`),
     `sectors_data(block_bio_queue) != 8 * P`, `sum(wrote) != P` in
     `writeback:writeback_single_inode`, or on `ext4` `jbd2:jbd2_start_commit`
     count `> 1` (which detects the 100 ms `writeback_inodes_sb` cutoff at
     `fs/fs-writeback.c:2162, 2195`, `v7.3-rc7` or the `ext4_sync_fs(sb, 0)` vs
     `s_rsv_conversion_wq` split at `fs/ext4/page-io.c:236-247`, `v7.3-rc7`).
