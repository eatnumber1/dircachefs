# F1417: per_open_flags_test's O_DIRECT case on btrfs, and the btrfs
# ordered-extent facts behind it

Written by: Claude Sonnet 5.5 (the change's worker, 2026-12-08), after a
first run by GLM-5.3-Flash, from the kernel read at Linux v6.18 and from
guest runs; Main ruled the shape of the change on 2026-12-07, row F1417.

Status: a fix note, not a survey. Every kernel claim below was read by
`git show v6.18:PATH` in `~/Sources/linux`; kernel citations are
`path:symbol`, the version once. The two flaky runs the fix answers are
`lanes/lane-24/.review/land-f1073b.log` and
`lanes/lane-103/.review/land-queue-failure.log` (from its line 5034), on
unchanged trees; excerpts of both are committed in `captures/` beside this
note (`land-f1073b-excerpt.log`, lines 1 to 32 of the first;
`land-queue-failure-excerpt.log`, lines 5032 to 5075 of the second), marked
`purpose: diagnostic`, and quoted below.

## The failure, and the race that makes it come and go

`//test/qemu:per_open_flags_test_btrfs`,
`PerOpenFlagsTest.ODirectReadsAndWritesBehaveLikeTheBackingPassthrough`
(`test/qemu/guest/per_open_flags_test.cc`): "backing pages cached after the
read" is 2 through dcfs and 0 natively, on unchanged trees. The first log
ends its presubmit on that test:

```capture=docs/plan/notes/F1417-odirect-btrfs/captures/land-f1073b-excerpt.log
FAIL: //test/qemu:per_open_flags_test_btrfs (Exit 1) (see /home/russ/.cache/bazel/_bazel_russ/49cca74991399adfd6b8569ba42275ea/execroot/_main/bazel-out/k8-fastbuild/testlogs/test/qemu/per_open_flags_test_btrfs/test.log)
//test/qemu:per_open_flags_test_btrfs                                    FAILED in 7.3s
```

The second shows the comparison that failed:

```capture=docs/plan/notes/F1417-odirect-btrfs/captures/land-queue-failure-excerpt.log
test/qemu/guest/per_open_flags_test.cc:333: Failure
Expected equality of these values:
  through_dcfs
    Which is: { "pwrite 8192 at 0: 8192", "backing pages cached after the write: 0", "pread 8192 at 0: 8192", "read back equals written: yes", "backing pages cached after the read: 2", "pwrite 4096 at 1: 4096", "pwrite 100 at 0: 100", "pread 100 at 0: 100", "pread 4096 at 1: 4096", "pread 4096 at the end: 0" }
  native
    Which is: { "pwrite 8192 at 0: 8192", "backing pages cached after the write: 0", "pread 8192 at 0: 8192", "read back equals written: yes", "backing pages cached after the read: 0", "pwrite 4096 at 1: 4096", "pwrite 100 at 0: 100", "pread 100 at 0: 100", "pread 4096 at 1: 4096", "pread 4096 at the end: 0" }
```

The chain, each step read at v6.18:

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

`test/qemu/guest/kernel_facts_btrfs_dio_test.cc` pins step 1 of the chain above,
the flags at add, by the btrfs ordered-extent trace flags
(include/trace/events/btrfs.h:btrfs_ordered_extent_add prints them through
show_ordered_flags): an O_DIRECT write to a checksummed file adds an ordered
extent whose flags say REGULAR and not DIRECT -- a kernel without commit
968f19c5b1b7 would add a DIRECT one and must fail -- and a NOCOW file's
carries DIRECT. Step 1 is pinned, with the NOCOW contrast. Step 2 (the
completion in a workqueue) and step 3 (the read's fallback) are cited, in
the test file's comment and below, not pinned.

### Why the read half is not a test

Main ruled on 2026-12-07, row F1417, a device-mapper design for it: a btrfs on a
dm-linear device, a buffered write, sync_file_range(SYNC_FILE_RANGE_WRITE) so
writeback creates the non-DIRECT ordered extent, DM_DEV_SUSPEND with the
noflush flag, and an O_DIRECT read of the range that must return the written
data, since true direct I/O would block on the suspended device. The design
was written and run; by the kernel's own order it cannot work on v6.18:

- An O_DIRECT read reaches fs/btrfs/direct-io.c:lock_extent_direct, where the
  -ENOTBLK is decided, only after mm/filemap.c:kiocb_write_and_wait has
  waited for the writeback of the read's range
  (fs/iomap/direct-io.c:__iomap_dio_rw calls it in its READ branch).
  With the device suspended and noflush, the write's bio is queued
  (drivers/md/dm.c:dm_submit_bio), its page stays under writeback, and the
  read waits for that writeback before it can reach the -ENOTBLK. The
  worker's run of the design is said to have hung there, at the child's read,
  for the 240 s guest allowance, but that run was not recorded: no capture of
  it exists, and the kernel-source argument here is what stands.
- Once the writeback is done, the extent's own completion needs no device
  I/O: fs/btrfs/ordered-data.c:btrfs_finish_ordered_extent queues it, and
  fs/btrfs/inode.c:btrfs_finish_one_ordered takes the extent lock, joins the
  transaction and inserts the file extent item in memory. The join is
  fs/btrfs/transaction.c:btrfs_join_transaction, which is start_transaction
  with TRANS_JOIN; fs/btrfs/transaction.c:join_transaction answers -EBUSY
  for a type that fs/btrfs/transaction.c:btrfs_blocked_trans_types blocks,
  and for TRANS_JOIN that is every state from TRANS_STATE_COMMIT_DOING on,
  after which start_transaction waits in wait_current_trans and tries again
  (it turns -EBUSY into -ENOENT only for TRANS_ATTACH and
  TRANS_JOIN_NOSTART; may_wait_transaction, true for TRANS_START alone,
  decides only whether start_transaction waits before it first joins). So a
  transaction commit that has reached TRANS_STATE_COMMIT_DOING holds the
  completion, and nothing else of its own steps does: a suspended device
  holds none of them, and neither does a freeze
  (fs/btrfs/super.c:btrfs_freeze commits the current transaction, which
  waits for the ordered extents first). What is left
  between the writeback and the completion is the workqueue, which no test
  can hold without racing it.

So the test ships step 1, puts this chain in its comment, and row
F1428 of `docs/plan/followups/` holds the open step.

## Failing against a mutant

The two tests pin existing kernel behaviour, so no code of dcfs fails first.
What shows they can fail is one run with both expectations reversed (the
checksummed file's extent expected DIRECT and not REGULAR; the NOCOW file's
expected not DIRECT), made and then reverted, so the mutated source is not
committed. The run was this, with `--nocache_test_results`:

`bazel test //test/qemu:kernel_facts_btrfs_dio_test`

It was made on the tip of the branch at the time, a7b01637b, with the test file
as of 479d3b7dc. Those ids, and the code: ids of this note's captures, are from
before the rebase that put the branch on main; on main the same commits, matched
by subject, are ee3ce0cc0 and 2ab5d8325. The run is the capture
`captures/mutant-red-tip.txt`, `purpose: diagnostic`. It failed both tests, and
no other:

```capture=docs/plan/notes/F1417-odirect-btrfs/captures/mutant-red-tip.txt
test/qemu/guest/kernel_facts_btrfs_dio_test.cc:200: Failure
Value of: flags
Expected: has substring "DIRECT"
  Actual: "REGULAR"
```

```capture=docs/plan/notes/F1417-odirect-btrfs/captures/mutant-red-tip.txt
test/qemu/guest/kernel_facts_btrfs_dio_test.cc:234: Failure
Value of: flags
Expected: has no substring "DIRECT"
  Actual: "REGULAR|DIRECT"
```

The second answer also shows what the NOCOW file's first write into a hole
allocates: a new extent, written direct -- REGULAR|DIRECT, DIRECT all the
same.

An earlier run of the same reversal, `captures/mutant-red.txt`, is kept. Its
tree was 3fa6ed30e plus the reversal, which is none of this branch's commits,
and its line numbers (189 and 223) are that tree's layout, which followed
10342a15b (c0d40b1f7 on main); it backs what the kernel prints for the two files
(REGULAR; REGULAR|DIRECT), not the tip's assertions.

With the right expectations the target passes: the same target at a7b01637b
(ee3ce0cc0 on main; the test file as of 479d3b7dc, 2ab5d8325 on main), manual
and so not run by land's presubmit, is the capture `captures/facts-green.txt`:

```capture=docs/plan/notes/F1417-odirect-btrfs/captures/facts-green.txt
//test/qemu:kernel_facts_btrfs_dio_test                                  PASSED in 4.4s

Executed 1 out of 1 test: 1 test passes.
```

The target is `//test/qemu:kernel_facts_btrfs_dio_test`, manual, part of the
weekly kernel facts (.github/workflows/ci.yml).
