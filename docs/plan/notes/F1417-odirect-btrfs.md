# F1417: per_open_flags_test's O_DIRECT case on btrfs, and the btrfs
# ordered-extent facts behind it

Written by: Claude Sonnet 5.5 (the change's worker, 2026-12-08), after a
first run by GLM-5.3-Flash, from the kernel read at Linux v6.18 and from
guest runs; Main ruled the shape of the change on 2026-12-07.

Status: a fix note, not a survey. Every kernel claim below was read by
`git show v6.18:PATH` in `~/Sources/linux`; kernel citations are
`path:symbol`, the version once. The two flaky runs the fix answers are
`lanes/lane-24/.review/land-f1073b.log` and
`lanes/lane-103/.review/land-queue-failure.log` (from its line 5034), on
unchanged trees.

## The failure, and the race that makes it come and go

`//test/qemu:per_open_flags_test_btrfs`,
`PerOpenFlagsTest.ODirectReadsAndWritesBehaveLikeTheBackingPassthrough`
(`test/qemu/guest/per_open_flags_test.cc`): "backing pages cached after the
read" is 2 through dcfs and 0 natively, on unchanged trees. The chain, each
step read at v6.18:

1. An O_DIRECT write to a checksummed file (the default) is done buffered:
   fs/btrfs/direct-io.c:btrfs_direct_write sends it to its `buffered:` path
   for an inode without BTRFS_INODE_NODATASUM, since commit 968f19c5b1b7
   (Linux v6.15-rc1, "btrfs: always fallback to buffered write if the inode
   requires checksum"). That path runs btrfs_fdatawrite_range,
   filemap_fdatawait_range and invalidate_mapping_pages, which is why 0 pages
   show after the write.
2. The ordered extent of that buffered write completes later, in a workqueue:
   fs/btrfs/ordered-data.c:btrfs_finish_ordered_extent queues its completion
   with btrfs_queue_ordered_fn, to fs_info->endio_write_workers.
3. An O_DIRECT read that runs before that completion finds a non-DIRECT
   ordered extent in fs/btrfs/direct-io.c:lock_extent_direct and gets
   -ENOTBLK; fs/iomap/direct-io.c:__iomap_dio_rw turns it into a buffered
   fallback ("magic error code to fall back to buffered I/O"), and
   fs/btrfs/file.c:btrfs_file_read_iter then reads through
   mm/filemap.c:filemap_read, which caches the file's pages: the 2.
4. Passthrough reads the backing with the client's O_DIRECT
   (fs/fuse/passthrough.c:fuse_passthrough_open opens the backing file with
   `file->f_flags`; fs/backing-file.c:backing_file_read_iter), so both legs
   race the same worker and only one of them can land inside the window.
   This is not a dcfs defect: dcfs does what the backing does.

## What the change does

- **A NOCOW case** (both paths, btrfs only): the file is created empty
  (through `dir`, as a client would) and given FS_NOCOW_FL while it is still
  empty on the real path -- fs/btrfs/ioctl.c:btrfs_ioctl_setflags sets
  BTRFS_INODE_NODATASUM with BTRFS_INODE_NODATACOW then -- and only then
  opened O_DIRECT. Its aligned write is true direct I/O, whose ordered extent
  carries BTRFS_ORDERED_DIRECT (fs/btrfs/direct-io.c:btrfs_create_dio_extent),
  so the read waits for it (fs/btrfs/direct-io.c:lock_extent_direct calls
  btrfs_start_ordered_extent for a DIRECT one) instead of racing its
  completion. The scenario and every compared line are the existing ones.
- **The default (checksummed) case with the race removed**: syncfs on a
  descriptor on the backing filesystem, the same call in both legs, between
  the aligned write and the read. It waits for the file system's ordered
  extents to complete (fs/btrfs/super.c:btrfs_sync_fs calls
  btrfs_wait_ordered_roots when wait is set, and
  fs/btrfs/ordered-data.c:btrfs_wait_ordered_extents waits on each extent's
  completion), so no ordered extent of the write is live when the read runs.
  An fsync would not: fs/btrfs/file.c:btrfs_sync_file waits for ordered
  extents only on a full sync, and a fast fsync waits only for writeback.
  The syncfs is setup, not a compared step: the race is in the backing, so
  removing it is not part of what is compared. ext4 and xfs keep running the
  scenario as they did, with one case: their aligned write is true direct
  I/O (fs/iomap/direct-io.c:iomap_dio_bio_iter), and nothing races.

## The kernel-fact tests

`test/qemu/guest/kernel_facts_btrfs_dio_test.cc` pins the write half of the
chain by the btrfs ordered-extent trace flags
(include/trace/events/btrfs.h:btrfs_ordered_extent_add prints them through
show_ordered_flags): an O_DIRECT write to a checksummed file adds an ordered
extent whose flags say REGULAR and not DIRECT -- a kernel without commit
968f19c5b1b7 would add a DIRECT one and must fail -- and a NOCOW file's
carries DIRECT. The read half is in the test file's comment (below).

### Why the read half is not a test

Main ruled on 2026-12-07 a device-mapper design for it: a btrfs on a
dm-linear device, a buffered write, sync_file_range(SYNC_FILE_RANGE_WRITE) so
writeback creates the non-DIRECT ordered extent, DM_DEV_SUSPEND with the
noflush flag, and an O_DIRECT read of the range that must return the written
data, since true direct I/O would block on the suspended device. The design
was written and run; it cannot work on v6.18, in the kernel's own order:

- An O_DIRECT read reaches fs/btrfs/direct-io.c:lock_extent_direct, where the
  -ENOTBLK is decided, only after mm/filemap.c:kiocb_write_and_wait has
  waited for the writeback of the read's range
  (fs/iomap/direct-io.c:__iomap_dio_rw calls it in its READ branch).
  With the device suspended and noflush, the write's bio is queued
  (drivers/md/dm.c:dm_submit_bio), its page stays under writeback, and the
  read waits for that writeback before it can reach the -ENOTBLK. The run
  hung there, at the child's read, for the whole 240 s guest allowance.
- Once the writeback is done, the extent's own completion needs no device
  I/O: fs/btrfs/ordered-data.c:btrfs_finish_ordered_extent queues it, and
  fs/btrfs/inode.c:btrfs_finish_one_ordered takes the extent lock, joins the
  transaction (fs/btrfs/transaction.c:join_transaction refuses only
  TRANS_ATTACH and TRANS_JOIN_NOSTART on a committing transaction, and
  may_wait_transaction waits for TRANS_START alone) and inserts the file
  extent item in memory. A suspended device holds none of that, and neither
  does a freeze (fs/btrfs/super.c:btrfs_freeze commits the current
  transaction, which waits for the ordered extents first). What is left
  between the writeback and the completion is the workqueue, which no test
  can hold without racing it.

So the test ships the write half, puts this chain in its comment, and row
F1418 of `docs/plan/followups/` holds the open step.

## Failing against a mutant

The two tests pin existing kernel behaviour, so no code of dcfs fails first.
What shows they can fail is one run with both expectations reversed (the
checksummed file's extent expected DIRECT and not REGULAR; the NOCOW file's
expected not DIRECT), made and then reverted, so the mutated source is not
committed. The run was this, with `--nocache_test_results`:

`bazel test //test/qemu:kernel_facts_btrfs_dio_test`

It failed both tests, and no other.

```capture=docs/plan/notes/F1417-odirect-btrfs/captures/mutant-red.txt
test/qemu/guest/kernel_facts_btrfs_dio_test.cc:189: Failure
Value of: flags
Expected: has substring "DIRECT"
  Actual: "REGULAR"
```

```capture=docs/plan/notes/F1417-odirect-btrfs/captures/mutant-red.txt
test/qemu/guest/kernel_facts_btrfs_dio_test.cc:223: Failure
Value of: flags
Expected: has no substring "DIRECT"
  Actual: "REGULAR|DIRECT"
```

The second answer also shows what the NOCOW file's first write into a hole
allocates: a new extent, written direct -- REGULAR|DIRECT, DIRECT all the
same. With the right expectations both tests pass; the target is
`//test/qemu:kernel_facts_btrfs_dio_test`, manual, part of the weekly kernel
facts (.github/workflows/ci.yml).
