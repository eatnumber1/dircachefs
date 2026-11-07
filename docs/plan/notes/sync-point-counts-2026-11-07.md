# Sync-Point I/O Counts That Load Cannot Move (25.28f.1)

Researched by: agy/gemini-4-argon-high (2026-11-07)
Fact-checked by: dcfs-reviewer/gemini-3.8-flash/high (2026-11-07): round 2
review (`.review/product/perf2-correctness-2-out/report.md`), findings fixed in
this commit.

Date: 2026-11-07
Step: `25.28f.1` (`docs/plan/phases/25-style-convergence.md:25-28f`)
Prior review: `.review/product/perf2-correctness-out/report.md`,
`.review/product/perf2-correctness-2-out/report.md`
Prior note: `docs/plan/notes/performance-measurement-2026-11-06.md`

Kernel citations below name `path:line` in `v7.3-rc7` (checked against the
pinned `6.18` series, `MODULE.bazel:alpine_index` -> `linux-virt`
`6.18.60-r0`, `third_party/linux/README.md:series-not-version`). QEMU
citations name `path:line` in QEMU `v11.0.3` (`MODULE.bazel:alpine_index`
-> `qemu-system-x86_64` `11.0.3-r0`,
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
  `struct bio` becomes a `struct request`, `blk_attempt_plug_merge`
  (`block/blk-merge.c:1082-1107`, called at `block/blk-mq.c:3146`, `v7.3-rc7`)
  and `blk_mq_attempt_bio_merge` (`block/blk-mq.c:3042-3056, 3166-3167`,
  calling `blk_mq_sched_try_merge` at `block/blk-merge.c:1150-1168`,
  `v7.3-rc7`) merge adjacent bios into in-flight or plugged requests and call
  `blk_account_io_merge_bio` (`block/blk-merge.c:932-939`, `v7.3-rc7`).
  When the host is loaded and virtio-blk completions are slower, requests
  stay in the scheduler queue longer, more bios merge, `write merges`
  rises, and `write I/Os` falls. (`cost_sum_disk_stats` in
  `test/qemu/guest/cost_lib.sh:cost_sum_disk_stats` adds fields 5 and 6 to
  recover pre-merge submissions, but still counts
  post-`__bio_split_to_limits` fragments at `block/blk-mq.c:3157` and
  `block/blk-merge.c:379-403`, `v7.3-rc7`.)
- **Flush requests (`flush I/Os`)**: `blk_insert_flush`
  (`block/blk-flush.c:384-461`, `v7.3-rc7`) and `blk_kick_flush`
  (`block/blk-flush.c:276-336`, `v7.3-rc7`) batch concurrent
  `REQ_PREFLUSH` and post-data `REQ_FUA` requests across two staging queues
  (`fq->flush_queue[0]` and `fq->flush_queue[1]`). `blk_account_io_flush`
  (`block/blk-flush.c:124-133`, `v7.3-rc7`) increments `STAT_FLUSH` only
  when `fq->flush_rq` actually issues to the driver.
- **`REQ_FUA`**: `struct disk_stats` has no counter for `REQ_FUA`. On a
  device that advertises `BLK_FEAT_FUA`, `blk_flush_policy`
  (`block/blk-flush.c:103-122`, `v7.3-rc7`) and `blk_insert_flush`
  (`block/blk-flush.c:388-438`, `v7.3-rc7`) leave `REQ_FUA` on the data
  request (`REQ_FSEQ_DATA`) without issuing a separate flush request, so
  `flush I/Os` does not count it at all.

### 1.2 Bio Submissions at `block:block_bio_queue`

`submit_bio_noacct_nocheck` (`block/blk-core.c:762-794`, `v7.3-rc7`) emits
`trace_block_bio_queue(bio)` (`block/blk-core.c:770`,
`include/trace/events/block.h:394-453`, `v7.3-rc7`) once per top-level
`submit_bio` call:

- It runs before `blk_mq_submit_bio` (`block/blk-mq.c:3104`, `v7.3-rc7`),
  before plug merging (`block/blk-merge.c:1082-1107`,
  `block/blk-mq.c:3146`, `v7.3-rc7`), before scheduler merging
  (`block/blk-mq.c:3042-3056, 3166`, `v7.3-rc7`), and before
  `blk_insert_flush` (`block/blk-mq.c:3205`, `v7.3-rc7`).
- It also runs before `__bio_split_to_limits` (`block/blk-mq.c:3157`,
  `v7.3-rc7`); if a bio is split to device queue limits,
  `bio_submit_split_bioset` (`block/blk-merge.c:119-139`, `v7.3-rc7`)
  resubmits the split piece with `split = true`
  (`block/blk-merge.c:136`, `v7.3-rc7`) and `BIO_TRACE_COMPLETION` already
  set on the original bio (`block/blk-core.c:769, 775`, `v7.3-rc7`), so
  device splitting does not multiply `block_bio_queue` events.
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
  `block/blk-cgroup.c:2201-2243`, `v7.3-rc7`) accounts `wbytes` and `wios`
  at the same submission point (only for non-root cgroups,
  `block/blk-cgroup.c:2212-2213`, `v7.3-rc7`), but attributes all bios
  without an explicit `bi_blkg` to `current`'s cgroup (so shared kthreads
  such as `kjournald2` or `btrfs-transaction` are not charged to the caller
  cgroup) and records neither `REQ_PREFLUSH` nor `REQ_FUA`.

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
     `REQ_OP_WRITE | REQ_SYNC | REQ_PREFLUSH | REQ_FUA` in
     `journal_submit_commit_record` (`fs/jbd2/commit.c:114-158, 151-155`,
     called at `fs/jbd2/commit.c:808, 901`, `v7.3-rc7`). Because
     `jbd2_trans_will_send_data_barrier` returned by `ext4_fsync_journal`
     is unused for non-regular files (`needs_barrier` stays `false` at
     `fs/ext4/fsync.c:131, 162, 165-169`, `v7.3-rc7`), no extra
     `blkdev_issue_flush` is sent. For `dir_fd_1 .. dir_fd_{N-1}`,
     `__jbd2_journal_force_commit` sees `!journal->j_running_transaction`
     (`fs/jbd2/journal.c:512`, `v7.3-rc7`) and returns `0` immediately.
     Result: **exact and timing-independent** (`1` jbd2 commit, `1`
     `REQ_PREFLUSH` bio, `1` `REQ_FUA` bio, `0` client file data pages).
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
     size exceeds one iclog buffer, `0` client file data pages).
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
     blocks and calls `write_all_supers(trans)` with `in_log_sync = true`
     (`max_mirrors = 1` at `fs/btrfs/tree-log.c:3552` and
     `fs/btrfs/disk-io.c:4152-4154`, `v7.3-rc7`), which calls
     `barrier_all_devices` -> `write_dev_flush`
     (`fs/btrfs/disk-io.c:4020-4033, 4171`, `v7.3-rc7`, submitting `1`
     `REQ_OP_WRITE | REQ_SYNC | REQ_PREFLUSH` bio) and `write_dev_supers`
     (`fs/btrfs/disk-io.c:3930-3944, 4215`, `v7.3-rc7`, submitting `1`
     primary superblock bio with
     `REQ_OP_WRITE | REQ_SYNC | REQ_META | REQ_PRIO | REQ_FUA`). Result:
     **exact and timing-independent** ($N$ `btrfs:btrfs_sync_log_enter`
     events, $N$ `REQ_PREFLUSH` bios, $N$ `REQ_FUA` bios, `0` full
     transaction commits, `0` client file data pages). (If instead every
     directory had an unlink/rename so `btrfs_log_dentry_safe` returns
     `BTRFS_LOG_FORCE_COMMIT` at `fs/btrfs/tree-log.c:7035, 7718`, `dir_fd_0`
     calls `btrfs_commit_transaction` at `fs/btrfs/file.c:1774`, advancing
     `fs_info->last_trans_committed` at `fs/btrfs/transaction.c:2634`, and
     `dir_fd_1 .. dir_fd_{N-1}` hit `skip_inode_logging` at
     `fs/btrfs/file.c:1507, 1658`, yielding `1` full commit, `1`
     `REQ_PREFLUSH` bio, and `1` `REQ_FUA` bio.)

2. **`syncfs(backing_fd)` (Strategy B) and Its Two Timing Hazards**:
   `SYSCALL_DEFINE1(syncfs, int, fd)` (`fs/sync.c:148-165`, `v7.3-rc7`) ->
   `sync_filesystem` (`fs/sync.c:30-71`, `v7.3-rc7`) runs four steps:
   (a) `writeback_inodes_sb(sb, WB_REASON_SYNC)` (`fs/sync.c:54`,
   `v7.3-rc7`);
   (b) `sb->s_op->sync_fs(sb, 0)` (`fs/sync.c:56`, `v7.3-rc7`);
   (c) `sync_inodes_sb(sb)` (`fs/sync.c:64`, `v7.3-rc7`);
   (d) `sb->s_op->sync_fs(sb, 1)` (`fs/sync.c:66`, `v7.3-rc7`).
   Two internal kernel races can move bio and commit counts during
   `sync_filesystem` even with all periodic timers disabled:
   - **Hazard 1 (the 100 ms `HZ / 10UL` bailout in `writeback_inodes_sb`)**:
     `writeback_inodes_sb` (`fs/fs-writeback.c:2998-3001`, `v7.3-rc7`) calls
     `__writeback_inodes_sb_nr` (`fs/fs-writeback.c:2949-2969`, `v7.3-rc7`),
     which sets `work.sync_mode = WB_SYNC_NONE` (`fs/fs-writeback.c:2956`,
     `v7.3-rc7`). In `WB_SYNC_NONE` mode, both `writeback_sb_inodes`
     (`fs/fs-writeback.c:2161-2163`, `v7.3-rc7`) and `__writeback_inodes_wb`
     (`fs/fs-writeback.c:2195-2196`, `v7.3-rc7`) break out of their
     writeback loop when `time_is_before_jiffies(start_time + HZ / 10UL)`
     (100 ms of guest jiffies). `sync_inodes_sb` (`fs/sync.c:64`, `v7.3-rc7`)
     then writes whatever pages remain using `WB_SYNC_ALL`. If step (a)
     crosses 100 ms on a slow run, an inode's page writeback is split between
     step (a) and step (c), changing the number of data bios
     (`count(block_bio_queue)`) and, on `ext4`, dirtying block-allocation
     metadata after step (b) already started committing transaction $T_1$.
   - **Hazard 2 (`ext4_sync_fs(sb, 0)` vs `sync_inodes_sb(sb)` race)**:
     On `ext4`, step (b) `ext4_sync_fs(sb, 0)` (`fs/ext4/super.c:6465-6510`,
     `v7.3-rc7`) calls `jbd2_journal_start_commit(sbi->s_journal, &target)`
     (`fs/ext4/super.c:6495`, `v7.3-rc7`), waking `kjournald2` to commit
     $T_1$ asynchronously while step (c) `sync_inodes_sb(sb)` writes and
     waits for data bios. Then step (d) `ext4_sync_fs(sb, 1)`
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
     `fs/ext4/page-io.c:163-233`, `v7.3-rc7`, which `ext4_sync_fs` flushes
     at `fs/ext4/super.c:6477`, `v7.3-rc7`), if `kjournald2` already locked
     $T_1$ (`T_LOCKED` at `fs/jbd2/commit.c:468`, `v7.3-rc7`), the
     unwritten-extent conversion opens a second transaction $T_2$ that
     `ext4_sync_fs(sb, 1)` must also commit (`2` jbd2 commits instead of
     `1`). On `XFS` and `btrfs`, step (b) `sync_fs(sb, 0)` is a no-op for
     log/transaction commit (`if (!wait) return 0;` in `xfs_fs_sync_fs` at
     `fs/xfs/xfs_super.c:871-872` and in `btrfs_sync_fs` at
     `fs/btrfs/super.c:1011-1014`, `v7.3-rc7`), so the commit only starts in
     step (d) `sync_fs(sb, 1)` after `sync_inodes_sb(sb)` has completed all
     data I/O.

### 1.3 Pages Written Back (`nr_written` / `WB_WRITTEN`)

When a page-cache folio finishes writeback, `__folio_end_writeback`
(`mm/page-writeback.c:2952-2987`, `v7.3-rc7`) increments the per-BDI
`WB_WRITTEN` counter by `nr = folio_nr_pages(folio)`
(`wb_stat_mod(wb, WB_WRITTEN, nr)` at `mm/page-writeback.c:576`, `v7.3-rc7`)
and the global vmstat `NR_WRITTEN` counter
(`node_stat_mod_folio(folio, NR_WRITTEN, nr)` at
`mm/page-writeback.c:2984`, `v7.3-rc7`, exposed as `nr_written` in
`/proc/vmstat`). The tracepoint `writeback:writeback_pages_written`
(`include/trace/events/writeback.h:435-445`, `v7.3-rc7`) is unrelated: it
only fires at the end of `wb_workfn` (`fs/fs-writeback.c:2513, 2523`,
`v7.3-rc7`) on the background flusher workqueue.

- Under `N x fsync(dir_fd)` (Strategy A), `0` dirty client regular-file
  pages are written back on `ext4` (under default `data=ordered,delalloc`,
  `ext4_da_write_begin` and `ext4_da_write_end` at
  `fs/ext4/inode.c:3124-3301`, `v7.3-rc7` do not call
  `ext4_jbd2_inode_add_write`, so unallocated dirty client file pages are
  not on `commit_transaction->t_inode_list` when `journal_submit_data_buffers`
  runs at `fs/jbd2/commit.c:234-263, 572`, `v7.3-rc7`), `0` on `XFS` (all
  metadata uses `struct xfs_buf` in `fs/xfs/xfs_buf.c:1285-1321`,
  `v7.3-rc7`, not page cache), and `0` on `btrfs` (`btrfs_sync_log` writes
  only `btree_inode` extent buffers of `root->log_root` and `log_root_tree`
  at `fs/btrfs/tree-log.c:3353, 3480-3482`, `v7.3-rc7`).
- Under `syncfs(backing_fd)` (Strategy B), `sync_filesystem`
  (`fs/sync.c:54, 64`, `v7.3-rc7`) writes back **all $P$ dirty client file
  pages** regardless of whether `writeback_inodes_sb` hits its 100 ms cutoff
  (because `sync_inodes_sb` writes any remainder synchronously). Thus the
  count of client file pages written back ($0$ vs $P$, or
  `P * (PAGE_SIZE / 512)` data sectors in `block:block_bio_queue`) is
  **100% invariant under host load and timing** across all three filesystems.

### 1.4 Summary of Candidate Sync-Point Counts

- **`/sys/block/<disk>/stat` (`write I/Os`, `flush I/Os`)**: decided at
  request completion (`block/blk-mq.c:1082-1101`,
  `block/blk-merge.c:932-939`, `block/blk-flush.c:124-133`, `v7.3-rc7`).
  **Moves with load** under both `N x fsync(dir_fd)` and `syncfs` because
  plug merging, scheduler merging, and `blk_insert_flush` coalescing depend
  on in-flight request residency time, and `REQ_FUA` is not counted at all.
- **Client file data pages / sectors written (`nr_written` in
  `/proc/vmstat`, non-`REQ_META` write sectors at `block:block_bio_queue`)**:
  decided in `__folio_end_writeback` (`mm/page-writeback.c:2984`, `v7.3-rc7`)
  and `submit_bio_noacct_nocheck` (`block/blk-core.c:770`, `v7.3-rc7`).
  **Exact and timing-independent**: `0` pages (`0` client data sectors) for
  `N x fsync(dir_fd)` vs all $P$ dirty client file pages ($8P$ 512-byte
  sectors for 4 KiB pages) for `syncfs(backing_fd)` on `ext4`, `xfs`, and
  `btrfs`.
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
to defer or disable it before the window, how its bios look in
`block:block_bio_queue`, and how the benchmark can detect it and fail the
run.

### 2.1 VFS / Page-Cache Flusher (`bdi_wq`, `"writeback"`)

- **Mechanism**: `wb_workfn` (`fs/fs-writeback.c:2495-2530`, `v7.3-rc7`) is
  scheduled via `wb->dwork` (`wb_wakeup_delayed` at
  `fs/fs-writeback.c:154-163`, `v7.3-rc7`) every
  `dirty_writeback_interval` centiseconds (`mm/page-writeback.c:102`,
  `v7.3-rc7`, default `500` = 5 s). `wb_check_old_data_flush`
  (`fs/fs-writeback.c:2377-2409`, `v7.3-rc7`) writes inodes dirtied more
  than `dirty_expire_interval` centiseconds ago (`mm/page-writeback.c:109`,
  `v7.3-rc7`, default `3000` = 30 s, checked in `wb_writeback` at
  `fs/fs-writeback.c:2288-2291`, `v7.3-rc7`). `wb_check_background_flush`
  (`fs/fs-writeback.c:2359-2375`, `v7.3-rc7`) writes pages when dirty memory
  exceeds `dirty_background_ratio` / `dirty_background_bytes`
  (`mm/page-writeback.c:74, 80`, `v7.3-rc7`).
- **Defer / disable**: Write `vm.dirty_writeback_centisecs = 0`
  (`dirty_writeback_centisecs_handler` at `mm/page-writeback.c:2162-2182`,
  `v7.3-rc7`; `wb_check_old_data_flush` and `wb_workfn` at
  `fs/fs-writeback.c:2385-2386, 2528-2529`, `v7.3-rc7` only run old-data
  flushing and re-arm `wb->dwork` when `dirty_writeback_interval != 0`),
  `vm.dirty_expire_centisecs = 360000`, `vm.dirty_background_ratio = 90`,
  and `vm.dirty_ratio = 95` (`mm/page-writeback.c:2231-2299`, `v7.3-rc7`).
- **Distinguish / fail**: In `block:block_bio_queue`, periodic/background
  flusher bios have `comm == "kworker/...-writeback"`. Wait: during
  `syncfs(backing_fd)`, `writeback_inodes_sb`
  (`fs/fs-writeback.c:2949-2969, 2998-3001`, `v7.3-rc7`) and `sync_inodes_sb`
  (`fs/fs-writeback.c:3028-3069`, `v7.3-rc7`) also dispatch work to `bdi_wq`
  (`wb_wait_for_completion`), so `kworker/...-writeback` is expected during
  `syncfs`, whereas any `kworker/...-writeback` bio or any
  `writeback:writeback_start` event with `reason != "sync"`
  (`include/trace/events/writeback.h:387-431`, `v7.3-rc7`) during
  `N x fsync(dir_fd)` (or with `reason == "periodic"` / `"background"`
  during `syncfs`) proves a flusher wakeup and must fail the run.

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
     (`fs/ext4/super.c:3847-3952`, kthread `"ext4lazyinit"` at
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
   - **Distinguish / fail**: Any bio in `block:block_bio_queue` with
     `comm == "ext4lazyinit"` fails the run.
3. **`s_sb_upd_work` (`update_super_work`)**:
   - **Mechanism**: Scheduled only on filesystem error/state updates
     (`fs/ext4/super.c:709-715, 723, 5463`, `v7.3-rc7`). None occurs on a
     healthy run.

### 2.3 XFS

1. **`xfsaild` (`xfsaild/<dev>`)**:
   - **Mechanism**: `xfsaild` (`fs/xfs/xfs_trans_ail.c:654-729`, kthread
     `"xfsaild/%s"` at `fs/xfs/xfs_trans_ail.c:961-962`, `v7.3-rc7`) calls
     `xfsaild_push` (`fs/xfs/xfs_trans_ail.c:536-652`, `v7.3-rc7`) to write
     dirty metadata buffers whose LSN is `<= ailp->ail_target` via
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
   - **Defer / prevent**: Set `fs.xfs.xfssyncd_centisecs = 720000` **before
     mounting** XFS (`fs/xfs/xfs_sysctl.c:90-97`, `v7.3-rc7`) so
     `xfs_log_worker` never calls `xfs_ail_push_all(mp->m_ail)`
     (`fs/xfs/xfs_log.c:1318`, `v7.3-rc7`), and size the XFS log
     (`mkfs.xfs -l size=256m`) so dirty metadata stays well below 25% of
     `l_logsize` (`fs/xfs/xfs_trans_ail.c:447`, `v7.3-rc7`) and below
     `XLOG_CIL_SPACE_LIMIT(log)` (`fs/xfs/xfs_log_priv.h:392-393`,
     `v7.3-rc7`).
   - **Distinguish / fail**: Every metadata buffer bio submitted by
     `xfsaild` has `comm == "xfsaild/<dev>"` in `block:block_bio_queue`
     (`xfs_buf_submit_bio` at `fs/xfs/xfs_buf.c:1285-1321`, `v7.3-rc7` runs
     in `xfsaild`'s task context). Neither `xfs_dir_fsync` nor
     `xfs_fs_sync_fs` waits on `xfsaild`. Any bio with `comm ~ /^xfsaild/`
     (or any `xfsaild` CIL flush) is purely asynchronous AIL writeback.
2. **`mp->m_log->l_work` (`xfs_log_worker` on `xfs-sync/<dev>`)**:
   - **Mechanism**: Delayed work queued by `xfs_log_work_queue`
     (`fs/xfs/xfs_log.c:1257-1263`, `v7.3-rc7`) every
     `msecs_to_jiffies(xfs_syncd_centisecs * 10)` (default `3000` cs = 30 s,
     `fs/xfs/xfs_globals.c:19`, `v7.3-rc7`). `xfs_log_worker`
     (`fs/xfs/xfs_log.c:1291-1322`, `v7.3-rc7`) calls `xfs_ail_push_all`
     (`fs/xfs/xfs_log.c:1318`, `v7.3-rc7`), forces the log if newly idle,
     and queues log covering (`xlog_covered_state`).
   - **Defer**: Set `sysctl fs.xfs.xfssyncd_centisecs=720000` (`7200` s max
     at `fs/xfs/xfs_sysctl.c:90-97` and `fs/xfs/xfs_globals.c:19`,
     `v7.3-rc7`) **before** mounting XFS (so the initial
     `xfs_log_work_queue(mp)` at mount uses 7200 s).
   - **Distinguish / fail**: Work runs on `xfs-sync/<dev>` (`comm` in
     `kworker/...-xfs-sync/...`).
3. **`mp->m_reclaim_work` (`xfs_reclaim_worker` on `xfs-reclaim/<dev>`) and
   `pag_blockgc_work` (`xfs_blockgc_worker` on `xfs-blockgc/<dev>`)**:
   - **Mechanism**: `xfs_reclaim_work_queue` (`fs/xfs/xfs_icache.c:202-212`,
     `v7.3-rc7`) arms `m_reclaim_work` for `xfs_syncd_centisecs / 6 * 10` ms
     (5 s default; 1200 s when `xfssyncd_centisecs=720000`), and
     `xfs_blockgc_queue` (`fs/xfs/xfs_icache.c:219-232`, `v7.3-rc7`) arms
     `pag_blockgc_work` for `xfs_blockgc_secs` s (default 300 s, max 86400 s
     via `fs.xfs.speculative_prealloc_lifetime` at
     `fs/xfs/xfs_sysctl.c:162-169`, `v7.3-rc7`).
   - **Defer**: Setting `fs.xfs.xfssyncd_centisecs=720000` and
     `fs.xfs.speculative_prealloc_lifetime=86400` before mount defers both
     to 20 min and 24 h.
4. **Background CIL push (`xlog_cil_push_background` on `xfs-cil/<dev>`)**:
   - **Mechanism**: Not a timer, but triggered during transaction commit
     when `atomic_read(&cil->xc_ctx->space_used) >= XLOG_CIL_SPACE_LIMIT(log)`
     (`fs/xfs/xfs_log_cil.c:1651`, `v7.3-rc7`).
   - **Prevent / fail**: With a 256 MiB log (`XLOG_CIL_SPACE_LIMIT = 32`
     MiB), 10,000 directory updates fit in one CIL checkpoint; verify that
     no `xfs:xlog_iclog_write` fires during the setup phase before the
     measured sync-point window starts.

### 2.4 btrfs

1. **`btrfs-transaction` (`transaction_kthread`)**:
   - **Mechanism**: `transaction_kthread` (`fs/btrfs/disk-io.c:1531-1591`,
     `v7.3-rc7`) wakes every `secs_to_jiffies(fs_info->commit_interval)`
     (`fs/btrfs/disk-io.c:1544, 1588`, `v7.3-rc7`, default
     `BTRFS_DEFAULT_COMMIT_INTERVAL = 30` s at `fs/btrfs/fs.h:350` and
     `fs/btrfs/disk-io.c:1900`, `v7.3-rc7`) and commits
     `fs_info->running_transaction` when
     `ktime_get_seconds() - cur->start_time >= fs_info->commit_interval`
     (`fs/btrfs/disk-io.c:1554-1575`, `v7.3-rc7`). It also wakes
     `btrfs-cleaner` (`wake_up_process(fs_info->cleaner_kthread)` at
     `fs/btrfs/disk-io.c:1580`, `v7.3-rc7`).
   - **Defer**: Mount with `-o commit=3600` (`Opt_commit_interval` in
     `fs/btrfs/super.c:221, 578-586`, `v7.3-rc7`).
   - **Distinguish / fail**: In `block:block_bio_queue`, a commit driven by
     `transaction_kthread` submits bios with `comm == "btrfs-transacti"`
     (whereas `btrfs_sync_fs` and `btrfs_sync_file` submit in the calling
     process's `comm`). Any bio with `comm == "btrfs-transacti"` or
     `"btrfs-cleaner"`, or any `btrfs:btrfs_transaction_commit`
     (`fs/btrfs/transaction.c:2330, 2369, 2425, 2574, 2623, 2640`,
     `include/trace/events/btrfs.h:228-249`, `v7.3-rc7`) during
     `N x fsync(dir_fd)`, fails the run.
2. **Async discard (`fs_info->discard_ctl.discard_workers`)**:
   - **Mechanism**: `set_device_specific_options`
     (`fs/btrfs/super.c:785-790`, `v7.3-rc7`) auto-enables
     `BTRFS_MOUNT_DISCARD_ASYNC` when the block device supports discard.
   - **Disable**: Mount with `-o nodiscard` (`Opt_discard` at
     `fs/btrfs/super.c:230, 486-491`, `v7.3-rc7`).

---

## 3. Would QEMU `-icount` (and Record/Replay) Make TCG Runs Deterministic?

1. **`-icount shift=N,sleep=off` with `-rtc clock=vm` makes guest timers a
   deterministic function of instruction count and guest idle points, but
   does NOT make host block I/O completion deterministic**:
   - In TCG mode (`accel/tcg/icount-common.c:41-46`, QEMU `v11.0.3`),
     `-icount shift=N` advances `QEMU_CLOCK_VIRTUAL` by $2^N$ ns per
     executed guest instruction (`icount_to_ns` at
     `accel/tcg/icount-common.c:156-159`, `qemu-options.hx:5333-5345`, QEMU
     `v11.0.3`). With `-rtc clock=vm` (`qemu-options.hx:5320-5325`, QEMU
     `v11.0.3`) and `sleep=off` (`qemu-options.hx:5352-5360`, QEMU
     `v11.0.3`), whenever the vCPU halts (`all_cpu_threads_idle()`),
     `icount_start_warp_timer` (`accel/tcg/icount-common.c:353-367`, QEMU
     `v11.0.3`) immediately warps `timers_state.qemu_icount_bias` to the
     next `QEMU_CLOCK_VIRTUAL` timer deadline without waiting for host real
     time (`QEMU_CLOCK_VIRTUAL_RT`).
   - However, as QEMU's record/replay documentation (`docs/devel/replay.rst`,
     lines 84-88 and 178-190, QEMU `v11.0.3`) explains, disk read/write/flush
     requests execute asynchronously in the host block layer and notify the
     guest via bottom halves (`QEMUBH`) when the QEMU main loop acquires the
     BQL. When record/replay is not active
     (`replay_mode == REPLAY_MODE_NONE`), `replay_add_event`
     (`replay/replay-events.c:102-110`, QEMU `v11.0.3`) invokes the
     completion bottom half immediately at whatever guest instruction count
     the vCPU has reached when the host OS finishes the I/O. Worse, with
     `sleep=off`, while the guest vCPU is idle waiting for a host
     `preadv`/`pwritev`/`fdatasync` to return, `icount_start_warp_timer`
     (`accel/tcg/icount-common.c:353-367`, QEMU `v11.0.3`) immediately warps
     `QEMU_CLOCK_VIRTUAL` forward to every pending guest timer deadline
     (`j_commit_timer`, `xfsaild`, `wb->dwork`), causing guest timers to
     fire *while waiting on host I/O*. With `sleep=on` (the default,
     `qemu-options.hx:5358`, QEMU `v11.0.3`), idle warping uses
     `QEMU_CLOCK_VIRTUAL_RT` (`accel/tcg/icount-common.c:252-273` and
     `accel/tcg/icount-common.c:368-387`, QEMU `v11.0.3`), which is host real
     time (`docs/devel/replay.rst`, lines 103-116 and 142-145, QEMU
     `v11.0.3`), so host I/O latency still determines how far the guest clock
     advances during every I/O wait.

2. **`-icount ...,rr=record|replay,rrfile=<file>` with `blkreplay` only
   makes a *replay* of a previously recorded trace deterministic, not the
   recording itself**:
   - Wrapping the drive in `-drive driver=blkreplay,...`
     (`docs/devel/replay.rst`, lines 158-169, QEMU `v11.0.3`;
     `block/blkreplay.c:62-129, 143-160`, QEMU `v11.0.3`) intercepts
     `bdrv_co_preadv`, `bdrv_co_pwritev`, and `bdrv_co_flush`, queues
     `REPLAY_ASYNC_EVENT_BLOCK` via `replay_block_event`
     (`replay/replay-events.c:156-163`, QEMU `v11.0.3`), and yields the
     coroutine until `replay_save_events` (in `rr=record`) or
     `replay_read_events` (in `rr=replay`) wakes `blkreplay_bh_cb`
     (`block/blkreplay.c:54-60`, `replay/replay-events.c:200-210, 272-287`,
     QEMU `v11.0.3`).
   - During `rr=record`, the instruction count written into `rrfile` before
     each `REPLAY_ASYNC_EVENT_BLOCK` (`replay/replay.c:207, 294-315`, QEMU
     `v11.0.3`) is still determined by when the host completes the I/O and
     when the main thread acquires `replay_mutex_lock` (`docs/devel/replay.rst`,
     lines 62-72 and 178-195, QEMU `v11.0.3`). A benchmark run of new code
     must execute live (not replay a stale `rrfile`), so `rr=record|replay`
     does not remove host-load dependence from fresh benchmark runs.

3. **Costs of `-icount` (and `rr`)**:
   - **No KVM**: `-icount` is TCG-only (`accel/tcg/icount-common.c:44-45`,
     QEMU `v11.0.3`).
   - **Single vCPU / no MTTCG**: `tcg_init_machine` disables MTTCG when
     `icount_enabled()` (`accel/tcg/tcg-all.c:127-132`, QEMU `v11.0.3`), and
     `tcg_set_thread` rejects `thread=multi`
     (`"No MTTCG when icount is enabled"` at `accel/tcg/tcg-all.c:197-199`,
     QEMU `v11.0.3`), forcing single-threaded round-robin TCG
     (`accel/tcg/tcg-accel-ops.c:209-215`, QEMU `v11.0.3`).
   - **Per-TB instrumentation and BQL/replay lock serialization**:
     `tcg_cpu_init_cflags` sets `CF_USE_ICOUNT` (`accel/tcg/tcg-accel-ops.c:69`,
     QEMU `v11.0.3`), adding instruction-counter decrements to every
     translated block (`accel/tcg/icount-common.c:73-91`, QEMU `v11.0.3`),
     and `qemu-options.hx:5346-5350` (QEMU `v11.0.3`) notes that instruction
     counts have little or no correlation with real CPU performance.

---

## 4. Recommended Measurement and Fail-Closed Checks for `25.28f.1`

Run under normal KVM (`/dev/kvm`), defer all periodic timers before setup,
and decide on **exact, submission-time and filesystem-level counts** captured
inside the guest around the sync-point window:

### 4.1 Pre-Window Setup (Defer Timers Before Mounting)

1. Set sysctls **before** formatting and mounting the backing device:
   - `vm.dirty_writeback_centisecs = 0`
     (`mm/page-writeback.c:2162-2182, 2267-2272`, `v7.3-rc7`)
   - `vm.dirty_expire_centisecs = 360000` (`mm/page-writeback.c:2274-2280`,
     `v7.3-rc7`)
   - `vm.dirty_background_ratio = 90`, `vm.dirty_ratio = 95`
     (`mm/page-writeback.c:74, 91, 2249-2265`, `v7.3-rc7`)
   - `fs.xfs.xfssyncd_centisecs = 720000` and
     `fs.xfs.speculative_prealloc_lifetime = 86400`
     (`fs/xfs/xfs_sysctl.c:90-97, 162-169`, `v7.3-rc7`)
2. Format and mount the backing filesystem with background workers disabled:
   - **`ext4`**: `mkfs.ext4 -E lazy_itable_init=0,lazy_journal_init=0`,
     mount `-o commit=3600,noinit_itable,no_prefetch_block_bitmaps`
     (`fs/ext4/super.c:2270-2282, 4076-4077`, `v7.3-rc7`).
   - **`xfs`**: `mkfs.xfs -l size=256m` (so $N = 10000$ directory updates stay
     below `XLOG_CIL_SPACE_LIMIT = 32` MiB at `fs/xfs/xfs_log_priv.h:392-393`
     and 25% of `l_logsize` at `fs/xfs/xfs_trans_ail.c:447`, `v7.3-rc7`).
   - **`btrfs`**: mount `-o commit=3600,nodiscard`
     (`fs/btrfs/super.c:486-491, 578-586`, `v7.3-rc7`).
3. Create the baseline directories, call `syncfs` once to start from a clean
   mounted state, then perform the $N \in \{1, 100, 10000\}$ directory
   mutations and write the $P$ dirty client file pages (e.g., $P = 1024$
   pages = 4 MiB) without syncing.

### 4.2 What to Capture in the Guest (Deciding Counts)

Using tracefs (`test/qemu/guest/tracefs.h:Tracefs`, following
`test/qemu/guest/flight_recorder.cc:SetUpInstance`), enable events filtered
to the backing block device `dev == MKDEV(major, minor)` (for `block` and
`fs` events) around the sync-point call and read `/proc/vmstat` before and
after:

1. **Client file data pages written back (`delta(nr_written)` from
   `/proc/vmstat` and non-`REQ_META` write sectors in
   `block:block_bio_queue`)**:
   - Decides whether the sync point flushes dirty client file data:
     exact `0` for `N x fsync(dir_fd)` vs exact $P$ pages ($8P$ sectors) for
     `syncfs(backing_fd)` (`mm/page-writeback.c:2984`,
     `block/blk-core.c:770`, `v7.3-rc7`).
2. **Durability barrier bios submitted (`block:block_bio_queue` with
   `rwbs` containing `'F'` before `'W'` for `REQ_PREFLUSH` and `'F'` after
   `'W'` for `REQ_FUA`, plus total write `nr_sector` summed from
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
   `block:block_bio_queue` write bio, `jbd2:jbd2_start_commit`,
   `xfs:xlog_iclog_write` (e.g., from `xlog_cil_push_background` at
   `fs/xfs/xfs_log_cil.c:1651`, `v7.3-rc7`), or
   `btrfs:btrfs_transaction_commit` occurs on the backing device, or
   `/proc/vmstat` `nr_dirty` drops below $P$.
3. **Forbidden background `comm` in `block:block_bio_queue` during the
   sync-point window**:
   - Any bio with `comm` matching `ext4lazyinit`, `xfsaild/*`,
     `kworker/*-xfs-sync/*`, `kworker/*-xfs-reclaim/*`,
     `kworker/*-xfs-blockgc/*`, `btrfs-transacti`, `btrfs-cleaner`, or
     `kworker/*-btrfs-discard*`.
   - During `N x fsync(dir_fd)`, any bio with `comm` matching
     `kworker/*-writeback` or any `delta(nr_written) != 0`.
   - During `syncfs(backing_fd)`, any `writeback:writeback_start` event on
     the backing BDI whose `reason` is not `"sync"`
     (`include/trace/events/writeback.h:387-431`, `v7.3-rc7`), or on `ext4`
     `jbd2:jbd2_start_commit` count `> 1` (which detects the 100 ms
     `writeback_inodes_sb` cutoff at `fs/fs-writeback.c:2162, 2195`,
     `v7.3-rc7` or the `ext4_sync_fs(sb, 0)` vs `rsv_conversion_wq` split).
