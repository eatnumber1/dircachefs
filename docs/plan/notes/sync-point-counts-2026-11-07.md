# Sync-Point I/O Counts That Load Cannot Move (25.28f.1)

Researched by: agy/gemini-4-argon-high (2026-11-07)
Fact-checked by: agy/claude-sonnet-5-5-medium (2026-11-07): rounds 1 and 2,
findings fixed in 0bcddd425 and 7a533aaee; yubaba/qwen3.8-27b#medium
(2026-11-07): round 3, its nit fixed in this commit

Date: 2026-11-07
Step: `25.28f.1` (`docs/plan/phases/25-style-convergence.md:25-28f`)
Prior review: `.review/product/perf2-correctness-out/report.md`,
`.review/product/perf2-correctness-2-out/report.md`,
`.review/product/perf2-factcheck-out/report.md`,
`.review/product/perf2-factcheck2-out/report.md`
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
- **Write-cache precondition (`BLK_FEAT_WRITE_CACHE`)**: In
  `submit_bio_noacct` (`block/blk-core.c:854-864`, `v7.3-rc7`), if
  `op_is_flush(bio->bi_opf)` (`include/linux/blk_types.h:469-472`, `v7.3-rc7`)
  and `!bdev_write_cache(bdev)` (`include/linux/blkdev.h:1416-1425`,
  `v7.3-rc7`), the block layer strips `REQ_PREFLUSH | REQ_FUA`
  (`bio->bi_opf &= ~(REQ_PREFLUSH | REQ_FUA)` at `block/blk-core.c:859`,
  `v7.3-rc7`) and completes zero-sector flushes immediately
  (`block/blk-core.c:860-862`, `v7.3-rc7`) before calling
  `submit_bio_noacct_nocheck(bio, false)` (`block/blk-core.c:925`, `v7.3-rc7`).
  Thus, `REQ_PREFLUSH` and `REQ_FUA` counts at `block:block_bio_queue` are
  non-zero (and match the filesystem submission sites) if and only if the
  guest block device advertises an enabled volatile write cache
  (`/sys/block/<disk>/queue/write_cache` reading `"write back\n"`,
  `queue_wc_show` at `block/blk-sysfs.c:557-562, 661`, `v7.3-rc7`). For
  `virtio-blk` drives (`test/qemu/scripts/run-qemu.sh:make_image`), QEMU
  `v11.0.3` defaults `BDRV_OPT_CACHE_WB` (`cache.writeback`) to `true`
  (`writethrough = !qemu_opt_get_bool(opts, BDRV_OPT_CACHE_WB, true)` at
  `blockdev.c:522` and `blk_set_enable_write_cache(blk, !writethrough)` at
  `blockdev.c:639`, QEMU `v11.0.3`), `DEFINE_BLOCK_PROPERTIES_BASE` defaults
  `write-cache` (`conf.wce`) to `ON_OFF_AUTO_AUTO`
  (`include/hw/block/block.h:77-78`, applied in
  `blkconf_apply_backend_options` at `hw/block/block.c:231-235, 249`, QEMU
  `v11.0.3`), and `virtio_blk_properties` defaults `config-wce`
  (`VIRTIO_BLK_F_CONFIG_WCE`) to `true` (`hw/block/virtio-blk.c:1900-1901`, so
  `virtio_blk_update_config` sets `blkcfg.wce = blk_enable_write_cache(s->blk)`
  at `hw/block/virtio-blk.c:1215` and `virtio_blk_get_features` advertises
  `VIRTIO_BLK_F_WCE` at `hw/block/virtio-blk.c:1294-1298`, QEMU `v11.0.3`); in
  the guest kernel, `virtblk_probe` reads `virtblk_get_cache_mode(vdev) == 1`
  (`drivers/block/virtio_blk.c:1071-1088`, `v7.3-rc7`) and sets
  `lim.features |= BLK_FEAT_WRITE_CACHE`
  (`drivers/block/virtio_blk.c:1508-1509`, `v7.3-rc7`; loop devices over
  tmpfs in `--ram-disks` also set `BLK_FEAT_WRITE_CACHE` at
  `drivers/block/loop.c:992-994`, `mm/shmem.c:5176-5185`, `v7.3-rc7`).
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
     `ext4` mount options). During the commit,
     `__jbd2_journal_clean_checkpoint_list` (`fs/jbd2/commit.c:530`,
     `v7.3-rc7`) drops any earlier transactions whose `bd_mapping` buffers
     have finished writeback; if `jbd2_journal_get_log_tail` then advances
     `first_block` past `journal->j_tail` by at least
     `journal->j_max_transaction_buffers` (`fs/jbd2/commit.c:779-791, 925-926`,
     `v7.3-rc7`), `jbd2_update_log_tail` (`fs/jbd2/journal.c:1055-1103`,
     `v7.3-rc7`) calls
     `jbd2_journal_update_sb_log_tail(journal, first_tid, first_block, REQ_FUA)`
     (`fs/jbd2/journal.c:1068, 1799`, `v7.3-rc7`), submitting `1` additional
     `REQ_FUA` bio (without `REQ_PREFLUSH`) for the journal superblock and
     emitting `jbd2:jbd2_update_log_tail` (`fs/jbd2/journal.c:1077`,
     `include/trace/events/jbd2.h:327-354`, `v7.3-rc7`) and
     `jbd2:jbd2_write_superblock` (`fs/jbd2/journal.c:1803`,
     `include/trace/events/jbd2.h:356-374`, `v7.3-rc7`). Because
     `jbd2_trans_will_send_data_barrier` returned by `ext4_fsync_journal` is
     unused for non-regular files (`needs_barrier` stays `false` at
     `fs/ext4/fsync.c:131, 162, 165-169`, `v7.3-rc7`), no extra
     `blkdev_issue_flush` is sent. For `dir_fd_1 .. dir_fd_{N-1}`,
     `__jbd2_journal_force_commit` sees `!journal->j_running_transaction`
     (`fs/jbd2/journal.c:512`, `v7.3-rc7`) and returns `0` immediately.
     Result: **exact and timing-independent** (`1` jbd2 commit, `1`
     `REQ_PREFLUSH` bio, `1 + count(jbd2:jbd2_update_log_tail)` `REQ_FUA`
     bios, `0` client file data sectors/pages).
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
     timing-independent** (`1` log force emitting `2` `xfs:xfs_log_force`
     events at `fs/xfs/xfs_log.c:3008` and `fs/xfs/xfs_log_cil.c:1921`, `1`
     `REQ_FUA` bio, `1` or `2` `REQ_PREFLUSH` bios depending only on whether
     the CIL checkpoint byte size exceeds one iclog buffer, `0` client file
     data sectors/pages).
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
     events at `fs/btrfs/tree-log.c:3315`, $N$ `REQ_PREFLUSH` bios, $N$
     `REQ_FUA` bios, `0` full transaction commits / `0`
     `btrfs:btrfs_transaction_commit` events, `0` client file data
     sectors/pages). (An unlink or rename in the protocol's same-directory
     case does not change this: the force-commit check is in
     `btrfs_log_inode`,
     `if (full_dir_logging && inode->last_unlink_trans >= trans->transid)`
     (`fs/btrfs/tree-log.c:7034-7037`, `v7.3-rc7`), and
     `btrfs_record_unlink_dir` sets the directory's `last_unlink_trans`
     (`fs/btrfs/tree-log.c:7995-7997`, `v7.3-rc7`) only for `for_rename`
     (`fs/btrfs/tree-log.c:7967-7968`, `v7.3-rc7`) -- true only across
     differing parent directories (`fs/btrfs/inode.c:8462-8467`,
     `v7.3-rc7`) -- and only if neither the directory nor the inode was
     already logged (`fs/btrfs/tree-log.c:7976-7977, 7985-7986`,
     `v7.3-rc7`). A same-directory unlink or rename sets only the unlinked
     file's field (`fs/btrfs/tree-log.c:7963-7965`, `v7.3-rc7`), so the
     caller's own fsync of the directory forces no full transaction commit.)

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
   and `btrfs` and holds the block-device buffer-cache folios backing `ext4`'s
   in-place metadata `struct buffer_head`s -- journaled metadata buffers after
   a journal commit or checkpoint, plus the superblock.) Two internal kernel
   races can move bio and commit counts during `sync_filesystem` even with all
   periodic timers disabled:
   - **Hazard 1 (the 100 ms `HZ / 10UL` bailout in `writeback_inodes_sb`)**:
     `writeback_inodes_sb` (`fs/fs-writeback.c:2998-3001`, `v7.3-rc7`) calls
     `__writeback_inodes_sb_nr` (`fs/fs-writeback.c:2949-2969`, `v7.3-rc7`),
     which queues work with `work.sync_mode = WB_SYNC_NONE`
     (`fs/fs-writeback.c:2956`, `v7.3-rc7`), `work.tagged_writepages = 1`
     (`fs/fs-writeback.c:2957`, `v7.3-rc7`), and
     `work.nr_pages = get_nr_dirty_pages()` (`fs/fs-writeback.c:2959, 3000`,
     `v7.3-rc7`). Because `work.tagged_writepages == 1`,
     `writeback_chunk_size` (`fs/fs-writeback.c:1996-1997`, `v7.3-rc7`)
     returns `LONG_MAX` (`wbc.nr_to_write = LONG_MAX` at
     `fs/fs-writeback.c:2106-2107`, `v7.3-rc7`), so step (a) has no per-inode
     chunk cap and cannot split a single inode between step (a) and step (d).
     However, in both `writeback_sb_inodes` (`fs/fs-writeback.c:2161-2166`,
     `v7.3-rc7`) and `__writeback_inodes_wb` (`fs/fs-writeback.c:2194-2199`,
     `v7.3-rc7`), once at least one page or inode has been written
     (`if (total_wrote)` / `if (wrote)`), the loop over `wb->b_io` breaks
     between inodes when `time_is_before_jiffies(start_time + HZ / 10UL)`
     (100 ms of guest jiffies) or `work->nr_pages <= 0`
     (`fs/fs-writeback.c:2122, 2164`, `v7.3-rc7`). Step (d) `sync_inodes_sb`
     (`fs/sync.c:64`, `fs/fs-writeback.c:3028-3069`, `v7.3-rc7`) then writes
     any remaining dirty inodes using `WB_SYNC_ALL` (`writeback_chunk_size`
     returning `LONG_MAX` at `fs/fs-writeback.c:1996-1997`, `v7.3-rc7`). If
     step (a) breaks between inodes across the 100 ms cutoff or exhausts its
     initial `get_nr_dirty_pages()` count before all dirty inodes are written,
     dirty inodes are split between step (a) and step (d), changing
     `writeback:writeback_start` pass counts, plug batching
     (`count(block_bio_queue)`), and, on `ext4`, dirtying block-allocation
     metadata in step (d) after step (b) already started committing
     transaction $T_1$.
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
     in step (e) `btrfs_sync_fs(sb, 1)` (`fs/btrfs/super.c:1016-1045`,
     `v7.3-rc7`).

### 1.3 Separating Client Data Writeback From Metadata Writes

When a page-cache folio starts writeback in `__folio_start_writeback`
(`mm/page-writeback.c:2989-3044`, `v7.3-rc7`) and finishes writeback in
`__folio_end_writeback` (`mm/page-writeback.c:2952-2987`, `v7.3-rc7`),
`__folio_end_writeback` increments both the per-BDI `WB_WRITTEN` counter
(`__wb_writeout_add` at `mm/page-writeback.c:2970`, calling
`wb_stat_mod(wb, WB_WRITTEN, nr)` at `mm/page-writeback.c:576`, `v7.3-rc7`)
and the global vmstat counter `NR_WRITTEN`
(`node_stat_mod_folio(folio, NR_WRITTEN, nr)` at `mm/page-writeback.c:2984`,
`v7.3-rc7`, exposed as `nr_written` in `/proc/vmstat`). However, `/proc/vmstat`
`nr_written` is both system-wide and, on `btrfs`, incremented by metadata
writes: `btrfs` stores extent buffers in `fs_info->btree_inode->i_mapping`
(`btrfs_init_btree_inode` at `fs/btrfs/disk-io.c:1898-1931, 3400`, `v7.3-rc7`),
and both `btrfs_sync_log` (`btrfs_write_marked_extents` ->
`filemap_fdatawrite_range` at `fs/btrfs/tree-log.c:3353, 3480-3482` and
`fs/btrfs/transaction.c:1165, 1195`, `v7.3-rc7`) and `btrfs_sync_fs(sb, 0)`
(`filemap_flush(fs_info->btree_inode->i_mapping)` at
`fs/btrfs/super.c:1012`, `v7.3-rc7`) invoke `btree_writepages` ->
`write_one_eb` -> `btrfs_meta_folio_set_writeback`
(`fs/btrfs/extent_io.c:2469, 2604`, `fs/btrfs/subpage.c:757-764, 783-784`,
`v7.3-rc7`) and `end_bbio_meta_write` -> `btrfs_meta_folio_clear_writeback`
(`fs/btrfs/extent_io.c:2397-2415`, `fs/btrfs/subpage.c:765-772, 783-784`,
`v7.3-rc7`), which calls `folio_end_writeback` and increments `nr_written`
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
     `v7.3-rc7`), commit records (`journal_submit_commit_record` at
     `fs/jbd2/commit.c:122, 155`, `v7.3-rc7`), and journal superblock
     writes (`jbd2_write_superblock` at `fs/jbd2/journal.c:1799`,
     `v7.3-rc7`); in addition, `__ext4_handle_dirty_metadata` marks every
     in-place metadata `struct buffer_head` in `sb->s_bdev->bd_mapping` with
     `set_buffer_meta(bh)` (`fs/ext4/ext4_jbd2.c:384`, `v7.3-rc7`), so any
     `bd_mapping` metadata buffer written by `sync_blockdev_nowait` /
     `sync_blockdev` (`fs/sync.c:60, 70`, `v7.3-rc7`) gets `REQ_META` from
     `if (buffer_meta(bh)) opf |= REQ_META;` in `submit_bh_wbc`
     (`fs/buffer.c:1103-1104`, `v7.3-rc7`).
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
  `xfs:xfs_log_force`, `btrfs:btrfs_sync_log_enter`, and
  `btrfs:btrfs_transaction_commit` with `state == TRANS_STATE_COMPLETED`)**:
  decided at `fs/jbd2/commit.c:461`, `fs/xfs/xfs_log.c:2826, 3008` and
  `fs/xfs/xfs_log_cil.c:1887, 1921`, `fs/btrfs/tree-log.c:3315`, and
  `fs/btrfs/transaction.c:2330, 2369, 2425, 2574, 2623, 2640` (`v7.3-rc7`).
  - For `N x fsync(dir_fd)`: **exact** (`ext4` = `1` commit; `xfs` = `1`
    force, which emits `2` `xfs:xfs_log_force` events at
    `xfs_log_force_seq` and `xlog_cil_force_seq`, when the CIL checkpoint is
    `< XLOG_CIL_SPACE_LIMIT`; `btrfs` = $N$ tree-log syncs and `0` full
    commits, i.e. `0` `btrfs:btrfs_transaction_commit` events of any `state`).
  - For `syncfs(backing_fd)`: **exact** on `xfs` (`1` force, `2`
    `xfs:xfs_log_force` events) and `btrfs` (`1` full commit, `1`
    `btrfs:btrfs_transaction_commit` event with
    `state == TRANS_STATE_COMPLETED` and `6` across all states); on `ext4`,
    `1` or `2` commits depending on the race between `ext4_sync_fs(sb, 0)`
    and `rsv_conversion_wq` / the 100 ms `writeback_inodes_sb` cutoff
    (`fs/fs-writeback.c:2162, 2195`, `v7.3-rc7`).
- **`REQ_FUA` bios at `block:block_bio_queue` (`rwbs` `'W.*F'`, requires
  `/sys/block/<disk>/queue/write_cache == "write back\n"`,
  `block/blk-core.c:854-864`, `block/blk-sysfs.c:557-562, 661`, `v7.3-rc7`)**:
  decided at `fs/jbd2/commit.c:152` and `fs/jbd2/journal.c:1068, 1077, 1799`,
  `fs/xfs/xfs_log.c:1625`, and `fs/btrfs/disk-io.c:3944` (`v7.3-rc7`).
  - For `N x fsync(dir_fd)`: **exact** (`ext4` =
    `1 + count(jbd2:jbd2_update_log_tail)`, where
    `count(jbd2:jbd2_update_log_tail)` is `0` or `1`; `xfs` = `1`; `btrfs` =
    $N$).
  - For `syncfs(backing_fd)`: **exact** on `xfs` (`1`) and `btrfs` (`1`); on
    `ext4`, equals
    `count(jbd2:jbd2_start_commit) + count(jbd2:jbd2_update_log_tail)`
    (`1`..`3`).
- **`REQ_PREFLUSH` bios at `block:block_bio_queue` (`rwbs` `'F.*W'`, requires
  `/sys/block/<disk>/queue/write_cache == "write back\n"`,
  `block/blk-core.c:854-864`, `block/blk-sysfs.c:557-562, 661`, `v7.3-rc7`)**:
  decided at `fs/jbd2/commit.c:152`, `fs/xfs/xfs_log.c:1622`,
  `fs/btrfs/disk-io.c:4027`, and `fs/ext4/super.c:6504` (`v7.3-rc7`).
  - For `N x fsync(dir_fd)`: **exact** (`ext4` = `1`; `xfs` = `1`, or `2` if
    the CIL checkpoint spans multiple iclogs; `btrfs` = $N$).
  - For `syncfs(backing_fd)`: **exact** on `xfs` (`1` or `2`) and `btrfs`
    (`1`); on `ext4` not exact: it is reported, with the bound `1`..`3` read
    from the source, which the run checks (a value outside it fails the run),
    because `jbd2_trans_will_send_data_barrier`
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
the workqueue name in `worker->desc` via
`strscpy(worker->desc, pwq->wq->name, WORKER_DESC_LEN)`
(`kernel/workqueue.c:3327`, `v7.3-rc7`; `wb_workfn` overrides `worker->desc`
to `"flush-%s"` via `set_worker_desc("flush-%s", bdi_dev_name(wb->bdi))` at
`fs/fs-writeback.c:2501`, `v7.3-rc7`) without modifying `current->comm`. The
`-<desc>` suffix appears only in `/proc/<pid>/{comm,stat,status}` where
`proc_task_name` calls `wq_worker_comm` (`fs/proc/array.c:100-119`,
`kernel/workqueue.c:6760-6794`, `v7.3-rc7`). Consequently:
- Dedicated `kthread_run` threads (`ext4lazyinit`, `xfsaild/<dev>`,
  `btrfs-transacti`, `btrfs-cleaner`) have their thread name in `current->comm`
  and are identified directly by the `comm` field of `block:block_bio_queue`.
- Workqueue items (`wb_workfn`, `ext4_discard_work`, `update_super_work`,
  `ext4_end_io_rsv_work`, `xfs_log_worker`, `xfs_reclaim_worker`,
  `xfs_blockgc_worker`, `xfs_inodegc_worker`, `xfs_end_io`,
  `btrfs_discard_workfn`, `btrfs_async_reclaim_metadata_space`,
  `btrfs_async_reclaim_data_space`, `btrfs_preempt_reclaim_metadata_space`,
  `btrfs_work_helper`) are identified by `workqueue:workqueue_execute_start`
  (`include/trace/events/workqueue.h:84-101`, emitted in `process_one_work` at
  `kernel/workqueue.c:3395`, `v7.3-rc7`), whose `function` field (`%ps` of
  `work->func`) prints the exact C function symbol. Because
  `workqueue:workqueue_execute_start` has no device or BDI field, work items
  that can also run for other block devices or wrapped workqueues (`wb_workfn`,
  `btrfs_work_helper`) are scoped to the backing device via subsystem
  tracepoints that carry the BDI name, device, or filesystem UUID
  (`writeback:writeback_start`, `writeback:writeback_single_inode`,
  `xfs:xfs_blockgc_worker`, `xfs:xfs_inodegc_worker`,
  `btrfs:btrfs_work_sched`).

### 2.1 VFS / Page-Cache Flusher (`bdi_wq`, `wb_workfn`)

- **Mechanism**: `wb_workfn` (`fs/fs-writeback.c:2495-2530`, initialized via
  `INIT_DELAYED_WORK(&wb->dwork, wb_workfn)` in `wb_init` at
  `mm/backing-dev.c:539`, `v7.3-rc7`) is queued on `bdi_wq` by
  `wb_wakeup_delayed` (`fs/fs-writeback.c:154-163`, `v7.3-rc7`) after
  `msecs_to_jiffies(dirty_writeback_interval * 10)` (`mm/page-writeback.c:102`,
  `v7.3-rc7`, default `500` cs = 5 s). Inside `wb_workfn`, `wb_do_writeback`
  (`fs/fs-writeback.c:2459-2489`, `v7.3-rc7`) drains explicit
  `wb_writeback_work` requests on `wb->work_list`, then calls
  `wb_check_start_all` (`fs/fs-writeback.c:2411-2432`, `v7.3-rc7`),
  `wb_check_old_data_flush`
  (`fs/fs-writeback.c:2377-2409`, `v7.3-rc7`, which writes inodes dirtied more
  than `dirty_expire_interval` centiseconds ago, `mm/page-writeback.c:109`,
  `v7.3-rc7`, default `3000` cs = 30 s, `fs/fs-writeback.c:2288-2291`), and
  `wb_check_background_flush` (`fs/fs-writeback.c:2359-2375`, `v7.3-rc7`, which
  writes pages when `wb_over_bg_thresh(wb)` is true at
  `mm/page-writeback.c:2144-2156`, `v7.3-rc7`).
- **Defer / disable**: Write `vm.dirty_writeback_centisecs = 0`
  (`dirty_writeback_centisecs_handler` at `mm/page-writeback.c:2162-2182`,
  `v7.3-rc7`), `vm.dirty_expire_centisecs = 360000`,
  `vm.dirty_background_ratio = 90`, and `vm.dirty_ratio = 95`
  (`mm/page-writeback.c:74, 91, 2249-2280`, `v7.3-rc7`). Note what
  `dirty_writeback_interval = 0` does and does not disable:
  `wb_check_old_data_flush` returns `0` immediately when
  `!dirty_writeback_interval` (`fs/fs-writeback.c:2385-2386`, `v7.3-rc7`), and
  the end of `wb_workfn` skips the periodic `wb_wakeup_delayed(wb)` re-arm when
  `!dirty_writeback_interval` (`fs/fs-writeback.c:2528-2529`, `v7.3-rc7`).
  However, when an inode is first dirtied during setup, `__mark_inode_dirty`
  still calls `wb_wakeup_delayed(wb)` (`fs/fs-writeback.c:2839`, `v7.3-rc7`),
  which queues `wb->dwork` with delay `msecs_to_jiffies(0) == 0`
  (`fs/fs-writeback.c:159-161`, `v7.3-rc7`); `wb_workfn` then runs once during
  setup, sees `wb->work_list` empty, `wb_check_old_data_flush == 0`, and
  `wb_over_bg_thresh(wb) == false` (because `dirty_background_ratio = 90`),
  writes `0` pages (`writeback:writeback_pages_written` with `pages == 0` at
  `fs/fs-writeback.c:2513`, rescuer path `2523`, `v7.3-rc7`), and does not
  re-arm `wb->dwork`.
- **Distinguish / fail**: Because `workqueue:workqueue_execute_start`
  (`function == wb_workfn`, `include/trace/events/workqueue.h:84-101`,
  `v7.3-rc7`) and `writeback:writeback_pages_written`
  (`include/trace/events/writeback.h:435-445`, emitted in `wb_workfn` at
  `fs/fs-writeback.c:2513, 2523`, `v7.3-rc7`) carry no BDI or device field, an
  unscoped check on `function == wb_workfn` or `pages != 0` could fail
  spuriously if another BDI in the guest runs writeback. Instead, scope VFS
  writeback checks to the backing BDI (`name == bdi_dev_name(wb->bdi)`) using
  `writeback:writeback_start` (`include/trace/events/writeback.h:387-433`,
  emitted in `wb_writeback` at `fs/fs-writeback.c:2280`, `v7.3-rc7`, fields
  `name`, `sb_dev`, `nr_pages`, `sync_mode`, `for_kupdate`, `for_background`,
  `reason`) and `writeback:writeback_single_inode`
  (`include/trace/events/writeback.h:769-827`, emitted in
  `__writeback_single_inode` at `fs/fs-writeback.c:1887`, `v7.3-rc7`, fields
  `name`, `ino`, `wrote`). During `N x fsync(dir_fd)`, any
  `writeback:writeback_start` on the backing BDI or any
  `writeback:writeback_single_inode` on the backing BDI with `wrote != 0`
  fails the run. During `syncfs(backing_fd)`, `writeback_inodes_sb`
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
     `fs/ext4/super.c:2280` and assigned to `journal->j_commit_interval` in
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
     (`fs/ext4/mballoc.c:3643-3691, 3784`, `v7.3-rc7`) is queued on
     `system_dfl_wq` by `ext4_process_freed_data` only when
     `test_opt(sb, DISCARD)` is set
     (`queue_work(system_dfl_wq, &sbi->s_discard_work)` at
     `fs/ext4/mballoc.c:4033-4039`, `v7.3-rc7`), and the worker calls
     `ext4_try_to_trim_range` (`fs/ext4/mballoc.c:3681-3682`, `v7.3-rc7`) to
     issue async discard bios when blocks are freed.
   - **Disable / fail**: Mount with `-o nodiscard` (also the default when
     `Opt_discard` is omitted at `fs/ext4/super.c:1847, 1910-1911`, `v7.3-rc7`),
     and fail closed if `workqueue:workqueue_execute_start` fires with
     `function == ext4_discard_work`.
4. **`s_sb_upd_work` (`update_super_work`)**:
   - **Mechanism**: `INIT_WORK(&sbi->s_sb_upd_work, update_super_work)`
     (`fs/ext4/super.c:5463`, `v7.3-rc7`) is scheduled via `schedule_work` in
     `flush_stashed_error_work` (`fs/ext4/super.c:709-726`, `v7.3-rc7`) only on
     filesystem error/state updates. Fail closed if
     `workqueue:workqueue_execute_start` fires with
     `function == update_super_work`.
5. **Completion-side unwritten-extent conversion (`sbi->rsv_conversion_wq`,
   `ext4_end_io_rsv_work`)**:
   - **Mechanism**: When a delalloc data bio completes, `ext4_end_bio`
     (`fs/ext4/page-io.c:341-387`, `v7.3-rc7`) calls `ext4_put_io_end_defer` ->
     `ext4_add_complete_io` (`fs/ext4/page-io.c:242-261, 313-321`, `v7.3-rc7`)
     to queue `ei->i_rsv_conversion_work`
     (`INIT_WORK(&ei->i_rsv_conversion_work, ext4_end_io_rsv_work)` at
     `fs/ext4/super.c:1439`, worker at `fs/ext4/page-io.c:293-298`, `v7.3-rc7`)
     on `sbi->rsv_conversion_wq` (`fs/ext4/super.c:5609-5610`, `v7.3-rc7`),
     which converts unwritten extents via `ext4_end_io_end` ->
     `ext4_convert_unwritten_io_end_vec` (`fs/ext4/page-io.c:167-204`,
     `v7.3-rc7`).
   - **Distinguish / fail**: During `N x fsync(dir_fd)`, no client data bio is
     submitted, so any `workqueue:workqueue_execute_start` with
     `function == ext4_end_io_rsv_work` fails the run. During
     `syncfs(backing_fd)`, if `ext4_end_io_rsv_work` runs after
     `ext4_sync_fs(sb, 0)` starts its commit, the second commit is caught by
     checking `count(jbd2:jbd2_start_commit) == 1`.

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
     and free log space is at least 25% of the log
     (`free_bytes >= log->l_logsize >> 2` at `fs/xfs/xfs_trans_ail.c:447-448`,
     `v7.3-rc7`),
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
   - **Mechanism**: Delayed work
     (`INIT_DELAYED_WORK(&log->l_work, xfs_log_worker)`
     at `fs/xfs/xfs_log.c:1356`, `v7.3-rc7`) queued by `xfs_log_work_queue`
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
     `fs/xfs/xfs_super.c:2304`, `v7.3-rc7`) for `xfs_syncd_centisecs / 6 * 10`
     ms (5 s default; 1200 s when `xfssyncd_centisecs = 720000`), and
     `xfs_blockgc_queue` (`fs/xfs/xfs_icache.c:219-232`, `v7.3-rc7`) arms
     `pag_blockgc_work`
     (`INIT_DELAYED_WORK(&pag->pag_blockgc_work, xfs_blockgc_worker)` at
     `fs/xfs/libxfs/xfs_ag.c:231`, `v7.3-rc7`) for `xfs_blockgc_secs` s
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
     (`fs/xfs/xfs_super.c:1253`, worker at `fs/xfs/xfs_icache.c:1952-1997`,
     workqueue allocated at `fs/xfs/xfs_super.c:668-670`, `v7.3-rc7`) is
     queued by `xfs_inodegc_queue` (`fs/xfs/xfs_icache.c:2174-2226`,
     `v7.3-rc7`) when an inode evicted from the VFS cache needs on-disk
     inactivation (e.g., an unlinked inode with `i_nlink == 0`,
     `xfs_inode_needs_inactive` at `fs/xfs/xfs_inode.c:1291-1336`, called at
     `fs/xfs/xfs_icache.c:2252`, `v7.3-rc7`).
   - **Prevent / fail**: No inode's link count reaches zero in the benchmark
     (section 4.1 step 4 unlinks only one of two hard links), and no inode is
     evicted in the window, since the benchmark keeps the client files open
     through it (an evicted inode with post-EOF or CoW blocks also needs
     inactivation), so
     `xfs_inodegc_worker` is never queued. Even so, the harness checks both
     `workqueue:workqueue_execute_start` (`function == xfs_inodegc_worker`) and
     `xfs:xfs_inodegc_worker` (`fs/xfs/xfs_icache.c:1984`,
     `fs/xfs/xfs_trace.h:512-526`, `v7.3-rc7`) and fails closed if either fires.
5. **Background CIL push (`xlog_cil_push_work` on `xfs-cil/<dev>`)**:
   - **Mechanism**: Not a timer, but triggered during transaction commit when
     `atomic_read(&cil->xc_ctx->space_used) >= XLOG_CIL_SPACE_LIMIT(log)`
     (`xlog_cil_push_background` at `fs/xfs/xfs_log_cil.c:1651`, queuing
     `cil->xc_ctx->push_work` via
     `queue_work(cil->xc_push_wq, &cil->xc_ctx->push_work)` at
     `fs/xfs/xfs_log_cil.c:1662`, initialized via
     `INIT_WORK(&ctx->push_work, xlog_cil_push_work)` at
     `fs/xfs/xfs_log_cil.c:108`, worker at `fs/xfs/xfs_log_cil.c:1376-1619`,
     `v7.3-rc7`).
   - **Prevent / fail**: Format with a 256 MiB log (`mkfs.xfs -l size=256m`, so
     `XLOG_CIL_SPACE_LIMIT = 32` MiB at `fs/xfs/xfs_log_priv.h:392-393`,
     `v7.3-rc7`). Because the exact CIL byte footprint of $N = 10{,}000$
     directory updates depends on the directory block and inode log-item sizes,
     the harness does not assume it stays below 32 MiB; instead, it checks
     during the setup phase (before the sync-point window starts) that
     `count(xfs:xlog_iclog_write) == 0` (`fs/xfs/xfs_log.c:1584`,
     `fs/xfs/xfs_trace.h:4948-5000`, `v7.3-rc7`) and fails closed if any
     background CIL push fired before the window.
6. **Completion-side ioend conversion (`mp->m_unwritten_workqueue`,
   `xfs_end_io`)**:
   - **Mechanism**: When a data write bio completes, `xfs_end_bio`
     (`fs/xfs/xfs_ioend.c:161-184`, `v7.3-rc7`) queues `ip->i_ioend_work`
     (`INIT_WORK(&ip->i_ioend_work, xfs_end_io)` at `fs/xfs/xfs_icache.c:123`,
     worker at `fs/xfs/xfs_ioend.c:133-158`, `v7.3-rc7`) on
     `mp->m_unwritten_workqueue` to append/convert extents in a transaction.
   - **Distinguish / fail**: During `N x fsync(dir_fd)`, no client data bio is
     submitted, so any `workqueue:workqueue_execute_start` with
     `function == xfs_end_io` fails the run.

### 2.4 btrfs

1. **`btrfs-transaction` (`transaction_kthread`) and `btrfs-cleaner`
   (`cleaner_kthread`)**:
   - **Mechanism**: `transaction_kthread` (`fs/btrfs/disk-io.c:1531-1591`,
     dedicated kthread created via
     `kthread_run(transaction_kthread, tree_root, "btrfs-transaction")` at
     `fs/btrfs/disk-io.c:3726-3728`, truncated to 15-char
     `current->comm == "btrfs-transacti"`, `v7.3-rc7`) wakes every
     `secs_to_jiffies(fs_info->commit_interval)`
     (`fs/btrfs/disk-io.c:1544, 1588`, `v7.3-rc7`, default
     `BTRFS_DEFAULT_COMMIT_INTERVAL = 30` s at `fs/btrfs/fs.h:350` and
     `fs/btrfs/disk-io.c:2863`, `v7.3-rc7`) and commits
     `fs_info->running_transaction` when
     `ktime_get_seconds() - cur->start_time >= fs_info->commit_interval`
     (`fs/btrfs/disk-io.c:1554-1575`, `v7.3-rc7`). It also wakes
     `btrfs-cleaner`
     (`kthread_run(cleaner_kthread, tree_root, "btrfs-cleaner")` at
     `fs/btrfs/disk-io.c:3719-3720`, `wake_up_process(fs_info->cleaner_kthread)`
     at `fs/btrfs/disk-io.c:1580`, `v7.3-rc7`).
   - **Defer**: Mount with `-o commit=3600` (`Opt_commit_interval` in
     `fs/btrfs/super.c:221, 578-586`, `v7.3-rc7`).
   - **Distinguish / fail**: Because both are dedicated kthreads, any bio in
     `block:block_bio_queue` with `comm == "btrfs-transacti"` or
     `comm == "btrfs-cleaner"`, or any `btrfs:btrfs_transaction_commit`
     (`fs/btrfs/transaction.c:2124, 2330, 2369, 2425, 2574, 2623, 2640`,
     `include/trace/events/btrfs.h:228-249`, `v7.3-rc7`) of any `state` during
     `N x fsync(dir_fd)`, fails the run.
2. **Async discard (`fs_info->discard_ctl.work`, `btrfs_discard_workfn`)**:
   - **Mechanism**: `set_device_specific_options`
     (`fs/btrfs/super.c:785-790`, `v7.3-rc7`) auto-enables
     `BTRFS_MOUNT_DISCARD_ASYNC` when the block device supports discard,
     initializing `INIT_DELAYED_WORK(&discard_ctl->work, btrfs_discard_workfn)`
     (`fs/btrfs/discard.c:805`, `v7.3-rc7`) and queuing it via
     `mod_delayed_work(discard_ctl->discard_workers, &discard_ctl->work, delay)`
     (`fs/btrfs/discard.c:458-459`, `v7.3-rc7`) on
     `discard_ctl->discard_workers` (`fs/btrfs/disk-io.c:1992-1993`, worker at
     `fs/btrfs/discard.c:518`, `v7.3-rc7`).
   - **Disable / fail**: Mount with `-o nodiscard` (`Opt_discard` at
     `fs/btrfs/super.c:230, 486-491`, `v7.3-rc7`), and fail closed if
     `workqueue:workqueue_execute_start` fires with
     `function == btrfs_discard_workfn`.
3. **Space-driven reclaim and btrfs internal workqueues
   (`btrfs_async_reclaim_metadata_space`, `btrfs_async_reclaim_data_space`,
   `btrfs_preempt_reclaim_metadata_space`, and `btrfs_work_helper` /
   `finish_ordered_fn`)**:
   - **Mechanism**: Space reservation pressure schedules
     `fs_info->async_reclaim_work` (`btrfs_async_reclaim_metadata_space`),
     `fs_info->async_data_reclaim_work` (`btrfs_async_reclaim_data_space`), or
     `fs_info->preempt_reclaim_work` (`btrfs_preempt_reclaim_metadata_space`)
     (`fs/btrfs/space-info.c:1271, 1293, 1512, 1525-1531`, `v7.3-rc7`), which
     flush delalloc pages via `flush_space` -> `shrink_delalloc` /
     `btrfs_start_delalloc_roots` (`fs/btrfs/space-info.c:720-775, 851-960`,
     `v7.3-rc7`). In addition, `struct btrfs_workqueue` items run through
     `INIT_WORK(&work->normal_work, btrfs_work_helper)`
     (`fs/btrfs/async-thread.c:292, 334`, `v7.3-rc7`) and emit
     `btrfs:btrfs_work_sched` (`fs/btrfs/async-thread.c:310`,
     `include/trace/events/btrfs.h:2427-2452, 2483-2488`, `v7.3-rc7`) with the
     filesystem `fsid` and unwrapped `func` (`%ps` of `work->func`, including
     ordered-extent completion `finish_ordered_fn` at
     `fs/btrfs/ordered-data.c:373-379, 418-427`, `v7.3-rc7`).
   - **Distinguish / fail**: Fail closed if `workqueue:workqueue_execute_start`
     fires with `function` matching `btrfs_async_reclaim_metadata_space`,
     `btrfs_async_reclaim_data_space`, or
     `btrfs_preempt_reclaim_metadata_space`, or if `btrfs:btrfs_work_sched`
     fires on the backing `fsid` with `func == finish_ordered_fn` during
     `N x fsync(dir_fd)`.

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
     `icount_start_warp_timer` (`accel/tcg/icount-common.c:292-391`,
     specifically the `if (!icount_sleep)` branch at
     `accel/tcg/icount-common.c:353-367`, QEMU `v11.0.3`) immediately warps
     `timers_state.qemu_icount_bias` to the next `QEMU_CLOCK_VIRTUAL` timer
     deadline without waiting for host real time (`QEMU_CLOCK_VIRTUAL_RT`).
   - However, as QEMU's record/replay documentation (`docs/devel/replay.rst`,
     lines 9-75 and 158-195, specifically lines 186-187, QEMU `v11.0.3`)
     explains, disk read/write/flush requests execute asynchronously in the
     host block layer and notify the guest via bottom halves (`QEMUBH`) when
     the QEMU main loop acquires the BQL. In `replay_bh_schedule_event` and
     `replay_bh_schedule_oneshot_event` (`replay/replay-events.c:125-144`, QEMU
     `v11.0.3`), the check is `if (events_enabled)` (`replay_enable_events` at
     `replay/replay-events.c:35-38`, QEMU `v11.0.3`), which stays `false` when
     record/replay is not active (`replay_mode == REPLAY_MODE_NONE`), so both
     functions call `qemu_bh_schedule` / `aio_bh_schedule_oneshot` directly at
     whatever guest instruction count the vCPU has reached when the host OS
     finishes the I/O. Worse, with `sleep=off`, while the guest vCPU is idle
     waiting for a host `preadv`/`pwritev`/`fdatasync` to return,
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
     (`docs/devel/replay.rst`, lines 158-195, QEMU `v11.0.3`;
     `block/blkreplay.c:54-129, 143-160`, QEMU `v11.0.3`) intercepts
     `bdrv_co_preadv`, `bdrv_co_pwritev`, `bdrv_co_pwrite_zeroes`,
     `bdrv_co_pdiscard`, and `bdrv_co_flush` (`blkreplay_co_preadv`,
     `blkreplay_co_pwritev`, `blkreplay_co_pwrite_zeroes`,
     `blkreplay_co_pdiscard`, `blkreplay_co_flush` at
     `block/blkreplay.c:74-129`, QEMU `v11.0.3`), queues
     `REPLAY_ASYNC_EVENT_BLOCK` via `block_request_create` ->
     `replay_block_event` (`block/blkreplay.c:62-72`,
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
     158-195, QEMU `v11.0.3`). A benchmark run of new code must execute live
     (not replay a stale `rrfile`), so `rr=record|replay` does not remove
     host-load dependence from fresh benchmark runs.

3. **Costs of `-icount` (and `rr`)**:
   - **No KVM**: `-icount` is TCG-only
     (`if (icount_enabled() && !tcg_enabled())` in `system/vl.c:2493-2496`:
     `error_report("-icount is not allowed with hardware virtualization")`,
     configured via `icount_configure` at
     `accel/tcg/icount-common.c:418-492`, QEMU `v11.0.3`).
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

1. Ensure the guest backing disk advertises write-back caching
   (`BLK_FEAT_WRITE_CACHE`), which `submit_bio_noacct` requires in order to
   preserve `REQ_PREFLUSH` and `REQ_FUA` up to `block:block_bio_queue`
   (`block/blk-core.c:770, 854-864`, `include/linux/blkdev.h:1416-1425`,
   `v7.3-rc7`). `test/qemu/scripts/run-qemu.sh` leaves QEMU's default
   `BDRV_OPT_CACHE_WB = true` (`blockdev.c:522, 639`, QEMU `v11.0.3`),
   `write-cache = ON_OFF_AUTO_AUTO` (`include/hw/block/block.h:77-78`,
   `hw/block/block.c:231-235, 249`, QEMU `v11.0.3`), and `config-wce = true`
   (`hw/block/virtio-blk.c:1215, 1294-1298, 1900-1901`, QEMU `v11.0.3`), so
   `virtblk_probe` -> `virtblk_get_cache_mode` sets `BLK_FEAT_WRITE_CACHE`
   (`drivers/block/virtio_blk.c:1071-1088, 1508-1509`, `v7.3-rc7`; loop
   devices over tmpfs in `--ram-disks` also set `BLK_FEAT_WRITE_CACHE` at
   `drivers/block/loop.c:992-994`, `mm/shmem.c:5176-5185`, `v7.3-rc7`). Verify
   in the guest before mounting that `/sys/block/<disk>/queue/write_cache`
   (`block/blk-sysfs.c:557-562, 661`, `v7.3-rc7`) equals `"write back\n"`.
2. Load `xfs` (so `init_xfs_fs` registers `fs.xfs.*` via `xfs_sysctl_register`
   at `fs/xfs/xfs_super.c:2674`, `fs/xfs/xfs_sysctl.c:185-191`, `v7.3-rc7`,
   `third_party/linux/README.md`) and set sysctls **before** formatting and
   mounting the backing device:
   - `vm.dirty_writeback_centisecs = 0`
     (`mm/page-writeback.c:2162-2182, 2267-2272`,
     `fs/fs-writeback.c:2385-2386, 2528-2529`, `v7.3-rc7`)
   - `vm.dirty_expire_centisecs = 360000` (`mm/page-writeback.c:2274-2280`,
     `v7.3-rc7`)
   - `vm.dirty_background_ratio = 90`, `vm.dirty_ratio = 95`
     (`mm/page-writeback.c:74, 91, 2249-2265`, `v7.3-rc7`)
   - `fs.xfs.xfssyncd_centisecs = 720000` and
     `fs.xfs.speculative_prealloc_lifetime = 86400`
     (`fs/xfs/xfs_sysctl.c:90-97, 162-169`, `v7.3-rc7`)
3. Format and mount the backing filesystem with background workers disabled:
   - **`ext4`**: `mkfs.ext4 -E lazy_itable_init=0,lazy_journal_init=0`,
     mount `-o commit=3600,noinit_itable,no_prefetch_block_bitmaps,nodiscard`
     (`fs/ext4/super.c:1847, 1910-1911, 2270-2282, 4076-4077`, `v7.3-rc7`).
   - **`xfs`**: `mkfs.xfs -l size=256m` (sizing `XLOG_CIL_SPACE_LIMIT = 32` MiB
     at `fs/xfs/xfs_log_priv.h:392-393` and the 25% `l_logsize` threshold to
     64 MiB at `fs/xfs/xfs_trans_ail.c:447`, `v7.3-rc7`).
   - **`btrfs`**: mount `-o commit=3600,nodiscard`
     (`fs/btrfs/super.c:486-491, 578-586`, `v7.3-rc7`).
4. In a guest with one vCPU, create the baseline directories and the client
   files, write all $P$ client pages (e.g., $P = 1024$ pages = 4 MiB) and
   call `syncfs` once, so every client block is allocated and written before
   the window. Then perform the $N \in \{1, 100, 10000\}$ directory
   mutations and overwrite the $P$ client pages without syncing, keeping the
   client files open until the window ends. On ext4 and
   xfs, overwriting written blocks allocates nothing and converts no
   unwritten extent, so no `ext4_end_io_rsv_work` conversion commit can split
   ext4's `syncfs` (ext4 keeps its default `dioread_nolock`,
   `fs/ext4/super.c:4458`, `v7.3-rc7`); btrfs overwrites copy on write and
   allocates new extents, which moves only its reported metadata counts. The
   mutations are two cases, run separately: creates only; and creates with
   one unlink and one rename. The unlink removes one name of a file created
   with two hard links, and the rename moves a name to one that does not
   exist, so no inode's link count reaches zero and nothing is inactivated on
   xfs (section 2); btrfs still records the unlink on the unlinked file's
   `last_unlink_trans` (`btrfs_record_unlink_dir`,
   `fs/btrfs/tree-log.c:7964`, `v7.3-rc7`), but a same-directory
   unlink/rename never sets the directory's field
   (`fs/btrfs/tree-log.c:7967-7968`, `fs/btrfs/inode.c:8462-8467`,
   `v7.3-rc7`), so the caller's own `fsync` forces no full transaction
   commit (section 1.2).

### 4.2 What to Capture in the Guest (Deciding Counts)

Using tracefs (`test/qemu/guest/tracefs.h:Tracefs`, following
`test/qemu/guest/flight_recorder.cc:SetUpInstance`), enable
`block:block_bio_queue` (filtered to `dev == MKDEV(major, minor)` of the
whole disk: `bio_dev` is `disk_devt(bio->bi_bdev->bd_disk)`,
`include/linux/bio.h:541-542`, `v7.3-rc7`, so give the backing its own
unpartitioned disk),
`writeback:writeback_single_inode`, `writeback:writeback_start`,
`workqueue:workqueue_execute_start`, and the per-filesystem commit/worker
events around the sync-point call:

1. **Client regular-file data written back vs sync-point metadata writes
   (`sectors_data(block_bio_queue)` with `'W'` and without `'M'` in `rwbs`,
   `sum(wrote)` from `writeback:writeback_single_inode`, and
   `sectors_meta(block_bio_queue)` with `'W'` and `'M'` in `rwbs`)**:
   - Every metadata bio submitted by `ext4`/`jbd2`, `xfs`, and `btrfs` during a
     sync point carries `REQ_META` (`'M'` in `rwbs`,
     `kernel/trace/blktrace.c:2212-2213`, `v7.3-rc7`), whereas regular-file
     data writeback (`iomap_add_to_ioend` at `fs/iomap/ioend.c:213`,
     `ext4_bio_write_folio` at `fs/ext4/page-io.c:462`, `btrfs_submit_bbio`
     for data inodes at `fs/btrfs/bio.c:907`, `v7.3-rc7`) submits
     `REQ_OP_WRITE` bios without `REQ_META`.
   - Unlike `/proc/vmstat` `nr_written` (which is global across all devices and
     increments on `btrfs` `btree_inode` metadata extent buffers in
     `__folio_end_writeback` at `mm/page-writeback.c:2984`, `v7.3-rc7`), both
     `sectors_data(block_bio_queue)` (`dev == MKDEV(major, minor)`, `'W'` in
     `rwbs` and `'M'` not in `rwbs`) and `sum(wrote)` in
     `writeback:writeback_single_inode`
     (`include/trace/events/writeback.h:769-827`,
     `fs/fs-writeback.c:1887`, `v7.3-rc7`) on the backing BDI are **exact `0`**
     for `N x fsync(dir_fd)` and **exact $8P$ sectors / $P$ pages** for
     `syncfs(backing_fd)` on all three filesystems (`ext4`, `xfs`, `btrfs`).
2. **Durability barrier bios submitted (`block:block_bio_queue` with
   `rwbs` containing `'F'` before `'W'` for `REQ_PREFLUSH` and `'F'` after
   `'W'` for `REQ_FUA`, plus `count_meta` and `sectors_meta` from
   `block:block_bio_queue`)**:
   - Under the write-cache precondition
     (`/sys/block/<disk>/queue/write_cache == "write back\n"`,
     `block/blk-core.c:854-864`, `block/blk-sysfs.c:557-562, 661`, `v7.3-rc7`),
     captures every `submit_bio` before plug merging, scheduler merging, or
     `blk_insert_flush` coalescing (`block/blk-core.c:770`,
     `kernel/trace/blktrace.c:2155-2216`, `v7.3-rc7`).
   - For `N x fsync(dir_fd)`, `REQ_PREFLUSH` and `REQ_FUA` counts are exact
     (`1` `REQ_PREFLUSH` and `1 + count(jbd2:jbd2_update_log_tail)` `REQ_FUA`
     on `ext4`, where `count(jbd2:jbd2_update_log_tail)` at
     `fs/jbd2/journal.c:1068, 1077, 1799`, `v7.3-rc7` is `0` or `1`; `1`..`2`
     `REQ_PREFLUSH` and `1` `REQ_FUA` on `xfs`; $N$ `REQ_PREFLUSH` and $N$
     `REQ_FUA` on `btrfs`).
3. **Filesystem journal / log / tree-log commits**:
   - **`ext4`**: count of `jbd2:jbd2_start_commit`
     (`include/trace/events/jbd2.h:34-62`, `fs/jbd2/commit.c:461`, `v7.3-rc7`)
     and `jbd2:jbd2_update_log_tail` (`include/trace/events/jbd2.h:327-354`,
     `fs/jbd2/journal.c:1077`, `v7.3-rc7`).
   - **`xfs`**: count of `xfs:xfs_log_force`
     (`fs/xfs/xfs_trace.h:1634-1650`, `v7.3-rc7`, which fires at
     `fs/xfs/xfs_log.c:2826, 3008` and `fs/xfs/xfs_log_cil.c:1887, 1921`, so
     `1` log force emits `2` `xfs:xfs_log_force` events at `xfs_log_force_seq`
     / `xfs_log_force` and `xlog_cil_force_seq`) and `xfs:xlog_iclog_write`
     (`fs/xfs/xfs_trace.h:4948-5000`, `fs/xfs/xfs_log.c:1584`, `v7.3-rc7`).
   - **`btrfs`**: count of `btrfs:btrfs_sync_log_enter`
     (`include/trace/events/btrfs.h:1588-1629`, `fs/btrfs/tree-log.c:3315`,
     `v7.3-rc7`) and `btrfs:btrfs_transaction_commit`
     (`include/trace/events/btrfs.h:120-127, 228-249`,
     `fs/btrfs/transaction.c:2124, 2330, 2369, 2425, 2574, 2623, 2640`,
     `v7.3-rc7`, filtered to `state == TRANS_STATE_COMPLETED` on line `2640`
     to count full commits; the site at `2124` is `cleanup_transaction`'s
     abort path, which never reaches that state, so the filter leaves it out).

### 4.3 Fail-Closed Checks That Detect Timer-Driven or Split Work

The guest harness must fail the run (never report a skewed count) if any of
the following holds:

1. **Write-cache precondition or tracefs buffer overflow**:
   - `/sys/block/<disk>/queue/write_cache` (`block/blk-sysfs.c:557-562, 661`,
     `v7.3-rc7`) is not `"write back\n"`.
   - Any per-CPU tracefs `per_cpu/cpu*/stats` shows `overrun > 0`,
     `commit_overrun > 0`, or `dropped_events > 0`
     (`test/qemu/guest/flight_reader.h:ParseFlightCpuStats`).
2. **Pre-sync leakage during setup**: between dirtying the $N$ directories +
   $P$ client file pages and starting the sync-point window, any
   `block:block_bio_queue` write bio on `dev == MKDEV(major, minor)`,
   `jbd2:jbd2_start_commit`, `xfs:xlog_iclog_write` (which also catches any
   background CIL push if $N = 10{,}000$ directory updates reached
   `XLOG_CIL_SPACE_LIMIT` at `fs/xfs/xfs_log_cil.c:1651`, `v7.3-rc7`),
   `btrfs:btrfs_transaction_commit` (of any `state`), or
   `writeback:writeback_single_inode` (`wrote > 0`) on the backing BDI occurs.
3. **Forbidden background kthreads or workqueue items during the sync-point
   window**:
   - Any `block:block_bio_queue` event on `dev == MKDEV(major, minor)` with
     `comm` matching the dedicated kthreads `ext4lazyinit`, `xfsaild/*`,
     `btrfs-transacti`, or `btrfs-cleaner`.
   - Any `workqueue:workqueue_execute_start` event with `function` matching
     `ext4_discard_work`, `update_super_work`, `xfs_log_worker`,
     `xfs_reclaim_worker`, `xfs_blockgc_worker`, `xfs_inodegc_worker`,
     `btrfs_discard_workfn`, `btrfs_async_reclaim_metadata_space`,
     `btrfs_async_reclaim_data_space`, or
     `btrfs_preempt_reclaim_metadata_space`, or any `xfs:xfs_blockgc_worker`
     or `xfs:xfs_inodegc_worker` event on `dev == MKDEV(major, minor)`.
   - During `N x fsync(dir_fd)`, any `workqueue:workqueue_execute_start` with
     `function` matching `ext4_end_io_rsv_work` or `xfs_end_io`, any
     `btrfs:btrfs_work_sched` on the backing `fsid` with
     `func == finish_ordered_fn`, any `btrfs:btrfs_transaction_commit` (of any
     `state`) in the creates-only case, or in the unlink-and-rename case any
     such event whose task (the trace header's `common_pid`) is not the
     benchmark's own or more than one with `state == TRANS_STATE_COMPLETED`,
     any `writeback:writeback_start` on the backing BDI
     (`name == bdi_dev_name(wb->bdi)`), any `writeback:writeback_single_inode`
     on the backing BDI with `wrote != 0`, or
     `sectors_data(block_bio_queue) != 0` (`'W'` without `'M'` in `rwbs`).
   - During `syncfs(backing_fd)`, any `writeback:writeback_start` event on the
     backing BDI (`name == bdi_dev_name(wb->bdi)`) whose `reason` is not
     `"sync"` (`include/trace/events/writeback.h:387-433`, `v7.3-rc7`),
     `sectors_data(block_bio_queue) != 8 * P`, `sum(wrote) != P` in
     `writeback:writeback_single_inode` on the backing BDI, or on `ext4`
     `jbd2:jbd2_start_commit` count `> 1` (which detects the 100 ms
     `writeback_inodes_sb` cutoff at `fs/fs-writeback.c:2162, 2195`,
     `v7.3-rc7`; the `ext4_sync_fs(sb, 0)` vs `sbi->rsv_conversion_wq` split
     at `fs/ext4/page-io.c:242-261`, `v7.3-rc7`, cannot occur, since section
     4.1 overwrites written blocks), or an ext4 `REQ_PREFLUSH` count outside
     section 1.4's bound `1`..`3`.
