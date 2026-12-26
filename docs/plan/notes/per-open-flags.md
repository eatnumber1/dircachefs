# Per-open flags on dcfs's two I/O paths: the audit of step 23.15

Step 23.15's audit (`docs/plan/phases/23-semantics-gaps.md`, "23.15 Per-open
flags on the declined (non-passthrough) path"): every open(2) flag and every
`RWF_*` flag, on the passthrough path and on the declined one, with who
honours it, where, and the test that pins it. The kernel is Linux v7.3-rc7
(`~/Sources/linux`), read by path and symbol; dcfs is cited by path and
symbol in this checkout. The guest runs Alpine's 6.18, and the guest tests
named below are the check that it agrees.

The **passthrough** path is an open whose OPEN reply carries a backing id:
`fs/fuse/passthrough.c:fuse_passthrough_open` opens the kernel's own backing
file with `backing_file_open(file, file->f_flags, ...)`, the caller's flags,
and reads and writes go `fs/fuse/file.c:fuse_file_read_iter` and
`fuse_file_write_iter` to `fs/backing-file.c:backing_file_read_iter` and
`backing_file_write_iter`. dcfs's shared descriptor (`BackingFile::fd`,
`dcfs/dir_cache_fs.h`) only names the object at registration
(`DirCacheFS::MakeBackingFile`); no read or write goes through it, and it is
`O_RDONLY` whatever the opens ask (F3096).

The **declined** path is an open with no backing id: the kernel refused the
registration (ELOOP for a backing stacked too deep, `fs/fuse/backing.c` and
`test/qemu/guest/stacked_backing_test.cc:AnOverlayOverAnOverlayIsServedByDcfsItself`),
or never granted `FUSE_CAP_PASSTHROUGH`. READ and WRITE then reach
`DirCacheFS::Read` and `DirCacheFS::Write`, which serve them through a
backing descriptor of dcfs's.

## Facts every row uses

1. FUSE sets no `fop_flags` and never sets `FMODE_NOWAIT` or
   `FMODE_CAN_ATOMIC_WRITE` on a file, so
   `include/linux/fs.h:kiocb_set_rw_flags` refuses `RWF_NOWAIT`,
   `RWF_ATOMIC` and `RWF_DONTCACHE` with EOPNOTSUPP before FUSE sees them,
   on both paths. (The one `FMODE_` FUSE sets is `FMODE_CREATED`, in
   `fs/fuse/dir.c:fuse_atomic_open`.)
2. `fs/open.c:do_dentry_open` returns early for `O_PATH` (no FUSE open), sets
   `FMODE_CAN_ODIRECT` because `fs/fuse/file.c:fuse_file_aops` has
   `direct_IO`, and clears `O_CREAT|O_EXCL|O_NOCTTY|O_TRUNC` from `f_flags`
   after the open. `fs/open.c:build_open_flags` adds `O_DSYNC` for
   `__O_SYNC` and strips `O_CLOEXEC`.
3. `fs/fuse/file.c:fuse_send_open` sends `f_flags & ~(O_CREAT|O_EXCL|O_NOCTTY)`
   and also clears `O_TRUNC` without `atomic_o_trunc`, which dcfs does not
   grant (`DirCacheFS::Init`). `fs/fuse/dir.c:fuse_create_open` strips only
   `O_NOCTTY` from a CREATE.
4. Every READ and WRITE carries the file's flags at the time of the request:
   `fs/fuse/file.c:fuse_read_args_fill` sets `read.in.flags = file->f_flags`,
   `fuse_send_write` sets `write.in.flags` from `fuse_write_flags` (`f_flags`,
   plus `O_DSYNC` and `O_SYNC` for a sync kiocb). libfuse copies them to
   `fi.flags` (`lib/fuse_lowlevel.c:_do_read`, `_do_write`, at the pin,
   3.18.2). A shared
   mapping's writeback (`fuse_writepages`, through `fuse_write_args_fill`)
   sends flags 0. Pinned natively, by a FUSE server of the test's own:
   `test/qemu/guest/kernel_facts_test.cc:FuseRequestFactsTest.AReadOrWriteCarriesTheFlagsTheFileHasThen`.
5. On the passthrough path, a synchronous read or write gives the backing
   kiocb the backing file's own flags plus the FUSE kiocb's
   `BACKING_IOCB_MASK` (`NOWAIT|HIPRI|DSYNC|SYNC|APPEND`;
   `fs/backing-file.c:iocb_to_rw_flags`, then
   `fs/read_write.c:do_iter_readv_writev`), so an `F_SETFL` on the FUSE file
   does not reach the backing file
   (`test/qemu/guest/kernel_facts_test.cc:ClearingItLeavesTheBackingFileDirect`).
   Asynchronous I/O (aio, io_uring) copies the FUSE kiocb's flags whole
   (`fs/backing-file.c:do_backing_file_read_iter`'s `kiocb_clone`,
   `do_backing_file_write_iter`).
6. On the declined path the kernel writes through: dcfs never asks for
   `FUSE_CAP_WRITEBACK_CACHE` (`DirCacheFS::Init`), so
   `fs/fuse/file.c:fuse_cache_write_iter` sends each write as FUSE_WRITE
   (`fuse_perform_write`, or `generic_file_direct_write` then `fuse_direct_IO`
   for `IOCB_DIRECT`), then calls `include/linux/fs.h:generic_write_sync`,
   which for a dsync kiocb calls `fs/sync.c:vfs_fsync_range` and so
   `fs/fuse/file.c:fuse_fsync`: a FUSE_FSYNC (with `FUSE_FSYNC_FDATASYNC`
   unless `IOCB_SYNC`) before the write returns. `DirCacheFS::Fsync` answers
   it with an fsync or fdatasync of the shared descriptor, then makes the
   cache durable. Pinned natively:
   `test/qemu/guest/kernel_facts_test.cc:FuseRequestFactsTest.ASyncWriteIsFollowedByAnFsyncBeforeItReturns`.
7. Nothing in the FUSE O_DIRECT path checks alignment
   (`fs/fuse/file.c:fuse_direct_IO`, `fuse_direct_io`, `__fuse_direct_read`;
   `mm/filemap.c:generic_file_read_iter`, `generic_file_direct_write`): a
   misaligned O_DIRECT request reaches dcfs as it was made. A READ at or past
   the FUSE inode's size is answered 0 by the kernel (`fuse_direct_IO`).
8. On Linux, pwrite(2) on an `O_APPEND` descriptor appends regardless of its
   offset ([pwrite(2), BUGS](https://man7.org/linux/man-pages/man2/pwrite.2.html#BUGS)).
   Read in Linux v7.3-rc7: `fs/read_write.c:ksys_pwrite64` calls `vfs_write`
   and `new_sync_write`; `include/linux/fs.h:init_sync_kiocb` takes the file's
   flags (`iocb_flags` maps `O_APPEND` to `IOCB_APPEND`), and
   `fs/read_write.c:generic_write_checks_count` sets the offset to EOF.
   This is source-derived, not a test of the declined append exceptions below.

## open(2) flags

"Kernel" means the VFS or FUSE decides before dcfs sees a request. Tests:
`per_open_flags_test` is
`test/qemu/guest/per_open_flags_test.cc:PerOpenFlagsTest`, run on ext4, xfs
and btrfs. A `per_open_flags_test` name below is the stem of two tests, one
for each path, whose names end in `Passthrough` and `Declined`; a name that
already ends in `Declined` runs on that path only. In both tables, `unit`
names are tests in `dcfs/dir_cache_fs_test.cc`; `guest` `X.sh` `name` is the
check `name` in `test/qemu/guest/X.sh` (`guest` `X.sh` alone, the whole
script); `guest` `X.cc` `Suite.Test` is that test in `test/qemu/guest/X.cc`
(`guest` `X.cc` `Suite`, the whole suite); and `DirCacheFS::` members are in
`dcfs/dir_cache_fs.cc`.

| Flag | Passthrough | Declined | Test |
|---|---|---|---|
| `O_RDONLY`, `O_WRONLY`, `O_RDWR` | kernel (`fs/namei.c:may_open`); the backing file has the caller's mode; dcfs refuses an immutable or append-only file at open (`DirCacheFS::OpenInode`) | kernel and the same `OpenInode`; dcfs reads through its shared descriptor, `O_RDONLY`, and writes through the write descriptor beside it (`DirCacheFS::ReopenToWrite`) | unit `DirCacheFSTest.WritableOpenOfAnImmutableFileIsRefused`, `DirCacheFSTest.WritableOpenOfAnAppendOnlyFileNeedsOAppend`; guest `write.sh` |
| `O_APPEND` | the backing file has it and `IOCB_APPEND` is forwarded: the backing filesystem appends | kernel: `fs/read_write.c:generic_write_checks_count` sets the offset to the FUSE inode's size, and dcfs writes there, except when the descriptor appends itself (fact 8): an append-only file's `write_fd`, or the open's own descriptor with `O_APPEND` for `O_DIRECT` or `O_NOATIME` (`DirCacheFS::IoFd`) | unit `DirCacheFSTest.AnAppendingWriterKeepsTheFirstWritersFd`; guest `write.sh` `write-append-echo` (passthrough); `per_open_flags_test` `ODirectAppendBySetflBehavesLikeTheBackingDeclined` (declined, with `O_DIRECT`) |
| `O_ASYNC` | no effect: only `fs/fcntl.c:setfl` and `fs/file_table.c:__fput` read it, and only to call an `f_op->fasync` neither file has | the same | none |
| `O_CLOEXEC` | kernel: stripped by `build_open_flags`, a descriptor flag | the same | none needed (FUSE never sees it) |
| `O_CREAT`, `O_EXCL` | kernel, then FUSE_CREATE (`fs/fuse/dir.c:fuse_atomic_open`) to `DirCacheFS::Create`, which creates with `fi.flags` (`dcfs/backing.cc:CreateAt`) | the same | unit `DirCacheFSTest.CreateWhoseObjectWasSeenRepliesEexist`; guest `create.sh` `create-excl` |
| `O_DIRECT` | the backing file has it: the backing filesystem does direct I/O and its alignment rules | **gap, fixed by this step**: dcfs read and wrote through its buffered shared descriptor, so no backing alignment error came back and the backing's page cache filled. Now dcfs serves a request whose flags carry `O_DIRECT` through a descriptor of the open's own, opened with them at the first such request; on a backing without direct I/O the open succeeds and the I/O fails (below) | `per_open_flags_test` `ODirectReadsAndWritesBehaveLikeTheBacking`, `ODirectBySetflBehavesLikeTheBackingDeclined`; guest `kernel_facts_test.cc` `ODirectPassthroughTest` |
| `O_DIRECTORY` | kernel (`build_open_flags`, `fs/namei.c:do_open`) | the same | none needed |
| `O_DSYNC`, `O_SYNC` | the backing file has them: each write syncs on the backing | kernel: fact 6, a FUSE_FSYNC after each write, so dcfs need not act on the flag. On both paths, not after a `copy_file_range` or an `fallocate`, which always come to dcfs: it syncs the file itself (F3087) | `per_open_flags_test` `SyncWritesAreWrittenBackBeforeTheyReturn`; `sync_open_test` |
| `O_LARGEFILE` | kernel: forced by the open syscalls (`fs/open.c`, `force_o_largefile`); `fs/open.c:generic_file_open` checks it | the same | none needed |
| `O_NOATIME` | the backing file has it: the backing's access time stays | **gap, fixed by this step**: dcfs read through its shared descriptor, which moved the backing's access time. Now as `O_DIRECT` | `per_open_flags_test` `ONoatimeReadsLeaveTheAccessTime`; unit `AtimeTest.ONoatimeOpenServesTheUnchangedAtime`; guest `atime.sh` `o-noatime-backing` (passthrough) |
| `O_NOCTTY` | kernel: cleared before FUSE sees it | the same | none needed |
| `O_NOFOLLOW` | kernel (`build_open_flags`, `fs/namei.c:may_open`) | the same | none needed |
| `O_NONBLOCK` | no effect on a regular file's I/O (`include/linux/fs.h:iocb_flags` maps no flag from it); at open it makes a lease break non-blocking (`include/linux/filelock.h:break_lease`) | the same at open; dcfs's own reopens add it (`DirCacheFS::OpenInode`) | none |
| `O_PATH` | kernel: no FUSE open | the same | guest `removed_test.cc` `RemovedTest.AnUnlinkedOpathFileAnswersAsTheBackingDoes` |
| `O_TMPFILE` | kernel, then FUSE_TMPFILE (`fs/fuse/dir.c:fuse_tmpfile`) to `DirCacheFS::Tmpfile`; the kernel's backing file has the caller's flags | the descriptor dcfs makes it with, and keeps to write through, has only `O_RDWR` and `O_EXCL` from them (`dcfs/backing.cc:TmpfileAt`); the request flags (fact 4) still reach `Read` and `Write`, so `O_DIRECT` and `O_NOATIME` are served as for any open | unit `DirCacheFSTest.TmpfileLinkedIntoANameIsACreate`; guest `copy.sh` |
| `O_TRUNC` | kernel: a SETATTR after the open (fact 3; `fs/namei.c:handle_truncate`) | the same | guest `write.sh` `write-truncate-open` |

## RWF_* flags

The nine of `include/uapi/linux/fs.h` (`RWF_SUPPORTED`), all checked first by
`include/linux/fs.h:kiocb_set_rw_flags`.

| Flag | Passthrough | Declined | Test |
|---|---|---|---|
| `RWF_HIPRI` | forwarded; the backing polls only for direct I/O | kernel: the FUSE request is not polled | none |
| `RWF_DSYNC`, `RWF_SYNC` | forwarded: the backing syncs | kernel: fact 6, a FUSE_FSYNC after the write | `per_open_flags_test` `SyncWritesAreWrittenBackBeforeTheyReturn` |
| `RWF_NOWAIT`, `RWF_ATOMIC`, `RWF_DONTCACHE` | kernel: EOPNOTSUPP (fact 1) | the same | none |
| `RWF_APPEND` | forwarded: the backing appends | kernel: the offset is the FUSE inode's size, as `O_APPEND` | none |
| `RWF_NOAPPEND` | a synchronous write on an `O_APPEND` file still appends: the backing file's own `IOCB_APPEND` stays (fact 5); an asynchronous one does not | kernel: the offset is the caller's; dcfs writes there, except through an append-only file's `write_fd` or the open's own `O_APPEND` descriptor for `O_DIRECT` or `O_NOATIME` (`DirCacheFS::IoFd`): these append (fact 8) | none |
| `RWF_NOSIGNAL` | not forwarded; only pipes and sockets read it | no effect on a regular file | none |

## What the step changed, and what it leaves

- **O_DIRECT and O_NOATIME, declined:** the flags of each READ and WRITE
  (fact 4) choose the descriptor. With neither flag, dcfs uses its shared
  descriptor as before. With either, it uses a descriptor of the open's own,
  a reopen of the shared one through `/proc/self/fd` with the request's
  access mode, `O_APPEND`, `O_DIRECT` and `O_NOATIME`, the flags the kernel's
  backing file would have had; it is reopened when an `F_SETFL` changes them
  (`O_APPEND` included: a descriptor kept with it would append a write the
  kernel placed, `per_open_flags_test`
  `ODirectAppendBySetflBehavesLikeTheBackingDeclined`).
  A direct request is one `pread` or `pwrite` through a page-aligned bounce
  buffer, so the backing's EINVAL for a misaligned offset or length comes
  back unchanged. The bounce buffer hides the caller's memory alignment: a
  buffer misaligned for the device's `dma_alignment` is EINVAL natively on
  ext4 and xfs (`fs/iomap/direct-io.c:iomap_dio_bio_iter_one` through
  `block/bio.c:bio_iov_iter_get_pages`;
  `test/qemu/guest/kernel_facts_test.cc:ODirectPassthroughTest.BehavesLikeTheBacking`),
  and served through dcfs: the kernel pins the caller's pages into the
  FUSE request (`fs/fuse/file.c:fuse_get_user_pages`) and copies them to
  or from dcfs's buffer only as dcfs reads the request or writes its reply
  (`fs/fuse/dev.c:fuse_copy_args`), so dcfs never sees their address.
- **Sync flags:** no change. The kernel's FUSE_FSYNC after each sync write
  (fact 6) is as durable as the native write, which
  `per_open_flags_test` `SyncWritesAreWrittenBackBeforeTheyReturn` pins by
  the backing's dirty pages (cachestat(2)). The formal model is unchanged:
  dcfs does not act on a sync flag itself.
- **A reopen the backing refuses, declined:** dcfs opens the open's own
  descriptor at the first READ or WRITE whose flags need it
  (`DirCacheFS::IoFd`), not at the open. Where the backing cannot do
  direct I/O (its file never gets `FMODE_CAN_ODIRECT`: its address space
  has no `direct_IO` and its `open` does not set the flag), a native
  `O_DIRECT` open fails with EINVAL (`fs/open.c:do_dentry_open`), and so
  does a native `F_SETFL` that sets `O_DIRECT` (`fs/fcntl.c:setfl`);
  through dcfs both succeed, since the FUSE file can do direct I/O (fact
  2), and each READ and WRITE with the flag then fails with the reopen's
  EINVAL. The same holds for any reopen the backing refuses after the open
  allowed it: of a file made immutable since a writable open, the reopen
  is EPERM, where the native descriptor reads on
  (`dcfs/dir_cache_fs_test.cc:DirCacheFSTest.ADirectReadOrWriteWhoseReopenTheBackingRefusesFails`).
  A reopen at the open would refuse an `O_DIRECT` open as natively, but
  not the `F_SETFL`, which no FUSE request carries, and no backing the
  tests can serve on the declined path refuses `O_DIRECT` (tmpfs does
  direct I/O, `mm/shmem.c:shmem_file_open`; ramfs has no file handles,
  no `s_export_op` in `fs/ramfs/inode.c`), so the reopen stays where the
  request is.
- **Left as they were:** the declined reopen at the request, not the open
  (above), and declined appends: an append-only file's `write_fd` or the
  open's own `O_APPEND` descriptor for `O_DIRECT` or `O_NOATIME` appends even
  with `RWF_NOAPPEND` (fact 8); otherwise the declined `O_APPEND` offset is
  the FUSE inode's size (stale if the backing grew behind dcfs). No test for
  `O_ASYNC`, `O_NONBLOCK`, `RWF_HIPRI` or `RWF_NOSIGNAL`, which change nothing
  on a regular file.
