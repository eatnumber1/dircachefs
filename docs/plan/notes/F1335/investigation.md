# F1335: what makes generic/130's Append test fail

Follows `docs/plan/notes/F1335/report.md` (called report.md below), which
is on the branch `f1335-generic130` at commit ff72b677e and was not on main
when this was written. russ, 2026-12-02: "Please have an agent investigate
the generic/130 failure. If necessary we can exempt it only until we move
away from Alpine."

## Answer

Neither package that moved has a regression, and busybox plays no part.

- **Native (no dcfs), the test fails on both kernels.** The guest's libc,
  Alpine v3.24's musl 1.2.6-r3, implements `pwrite()` and `pwritev()` as
  `pwritev2()` with `RWF_NOAPPEND`. So `xfs_io -a -c "pwrite -S 0x61 0 10"`
  writes at offset 0 even though the file is open with `O_APPEND`. musl was
  1.2.6-r3 throughout the window, and generic/130 fails natively on
  6.18.65 as it does on 6.18.66.
- **Through dcfs, the result changed with the linux-virt package. Why is a
  hypothesis.** Observed: generic/130 passes through dcfs on 6.18.65 and
  fails on 6.18.66 with the native diff. The A/B below swaps the whole
  linux-virt package, so the kernel or its modules (`fuse.ko` among them)
  moved the result.

  The hypothesis: Linux 6.18.66 carries "backing-file: pass RWF_NOAPPEND
  to synchronous writes" (dcd0f4b14395, upstream afa735786a89). dcfs asks
  for FUSE passthrough. In the local Linux tree (v7.3-rc7, not 6.18.y), a
  `pwritev2` syscall builds a synchronous kiocb, and a passthrough write
  takes the synchronous branch of `fs/backing-file.c`, the branch that this
  commit fixes (paths and symbols under (c)). Up to 6.18.65 that branch
  dropped `RWF_NOAPPEND`, so the backing file, opened with `O_APPEND`,
  appended, and the test passed through dcfs because of the kernel bug.

  Not shown: that the kernel granted dcfs passthrough in these runs. The
  captures lack dcfs's log line that says whether it was granted. Both dcfs
  captures carry `dcfs_writes=6 dcfs_write_bytes=8192` in their `COST`
  line: dcfs's own processes wrote to the disks. Until a run logs the
  grant, that counter stands as evidence against the hypothesis (what it
  measures, and why it does not settle the question, is under (c)). Also
  unverified: that the same path holds in 6.18.y (its source was not read),
  and that this commit is the change (it rests on the commit's changelog
  message, the only one in 6.18.66 about this path; its 6.18.y diff was not
  read).

dcfs now does what the backing does
([behave like the backing](/docs/rules/design/behave-like-backing.md)).
The expected output of generic/130 assumes that a positional write to an
`O_APPEND` file appends. musl's `pwrite` does not do that. Pinning
linux-virt to 6.18.65 would bring shard 6 back to green only through
whatever 6.18.65 did differently, the kernel bug if the hypothesis holds.
Whatever moved made dcfs give the native result, not diverge from it, so
there is no kernel regression and no upstream kernel report to write. The
exemption fits russ's "until we move away from Alpine": the cause is
Alpine's libc. I did not run the test under another libc.

## The runs

Each run is generic/130 alone, from this branch (main at 73662f929). The
cmdline of `xfstests_dev_native_test_*` (native) or `xfstests_dev_test_*`
(through dcfs) in `test/qemu/BUILD.bazel` was set to
`xfstests_run=generic/130 xfstests_timeout=120` (plus `xfstests_native=1`
for native) for the runs and reverted afterwards, never committed. The
userland in every run is this lane's Alpine fetch of 2026-12-01 21:35
(busybox-static 1.37.0-r32, musl 1.2.6-r3, xfsprogs 7.0.1-r0). What varies
is the whole linux-virt package: the kernel and its modules. The guest's
modules come from the same repository: the genrule
`//test/qemu:modules_ext4_fuse_virtio_blk_cpio` (made by `modules_cpio` in
`test/qemu/modules.bzl`) packs the ext4, fuse and virtio_blk modules from
`//third_party/linux:package`, whose source is `@alpine_linux_virt//:root`
(`third_party/linux/BUILD.bazel`), and the native 6.18.65 capture shows
that genrule rebuilt. So the modules, `fuse.ko` among them, are a second
variable beside the kernel image; the A/B does not separate them. The
notes of the 6.18.65 captures say "only the kernel moved back"; read that
as the whole linux-virt repository (captures are not edited). busybox and
the rest of the userland stay at r32. The 6.18.65 runs use
`--override_repository=alpine_linux_virt=<dir>`, where `<dir>` is the
`alpine_linux_virt` repository that another output base fetched on
2026-11-30 at 18:22. Its `BUILD.bazel` is identical to today's, and its
`root/boot/` holds `config-6.18.65-0-virt`. The flag is documented in
`bazel help test --long` (Bazel 9.2.0): "Override a repository with a local
path in the form of `{repository name}={path}`, where the repository name
can be either a canonical name or an apparent name from the point of view of
the main repository."

| Kernel (guest's `boot: kernel` line) | native ext4 | through dcfs on ext4 |
|---|---|---|
| 6.18.65-0-virt | fail: [capture](captures/g130-native-ext4-6.18.65.log) | **pass**: [capture](captures/g130-dcfs-ext4-6.18.65.log) |
| 6.18.66-0-virt | fail: [capture](captures/g130-native-ext4-6.18.66.log) | fail: [capture](captures/g130-dcfs-ext4-6.18.66.log) |

Every failure is the same Append diff (quoted under (a)). The dcfs pass on
6.18.65 reads `xfstests: generic/130 pass 15s` and
`SUMMARY fstype=ext4 native=0 tests=1 pass=1 fail=0`. Each cell is a single
run, on ext4 only. xfs and btrfs were not rerun here; report.md has them
failing natively on 6.18.66.

Three captures (native on both kernels, dcfs on 6.18.66) carry
`run-qemu.sh: load-starved` (host CPU pressure 28 % to 37 % of the wall)
and end `== RESULT: PASS [load-starved] ==`. That line, like Bazel's
`PASSED`, is the dev target's exit, which is 0 even when a test fails
(each capture has `code: 0`). The verdicts in the table come from each
capture's `xfstests: generic/130 pass|fail` line and its
`xfstests.sh: SUMMARY` line, and every failure is a content diff, not a
timeout (`timeout=0`). The load could slow a run but not change the bytes
read back, so the verdicts do not rest on timing.

## (a) The step, its diff and the binary

Where the sources outside the repository were read:

- xfstests v2026.05.17 (the `xfstests` http_archive of `MODULE.bazel`, with
  the repository's patch applied), read as Bazel extracted it, under
  `external/+http_archive+xfstests/` in this lane's output base.
- Alpine's packages, read the same way, under
  `external/+alpine_package+<name>/root/` in that output base.
- Linux, read in a local clone checked out at v7.3-rc7 (`git describe`).
  That is not 6.18.y, the guest's kernel: every kernel citation below is
  to v7.3-rc7.

The test is `tests/generic/130` of xfstests v2026.05.17. The Append test is
the block that begins `echo "Append test"`:

```bash
echo "Append test"
echo "append to me" > $SCRATCH_MNT/append
$XFS_IO_PROG -a -c "pwrite -S 0x61 0 10" \
    -c "pread -v 0 24"\
    $SCRATCH_MNT/append | _filter_xfs_io_unique
```

Each failing run's diff is the same. This is from
[g130-native-ext4-6.18.66.log](captures/g130-native-ext4-6.18.66.log), with
the runner's `xfstests:   > ` prefix taken off each line:

```text
 Append test
 wrote 10/10 bytes at offset 0
 XXX Bytes, X ops; XX:XX:XX.X (XXX YYY/sec and XXX ops/sec)
-00000000:  61 70 70 65 6e 64 20 74 6f 20 6d 65 0a 61 61 61  append.to.me.aaa
-00000010:  61 61 61 61 61 61 61  aaaaaaa
-read 23/24 bytes at offset 0
+00000000:  61 61 61 61 61 61 61 61 61 61 6d 65 0a  aaaaaaaaaame.
+read 13/24 bytes at offset 0
```

The 13 bytes "append to me\n" are written correctly, and then the 10 bytes
of 0x61 land at offset 0 instead of offset 13.

The step runs these programs:

- `echo ... >`: bash's builtin echo and redirection. The test's shebang is
  `#! /bin/bash`, from Alpine's bash 5.3.9-r1.
- `xfs_io`: xfsprogs 7.0.1-r0, `/usr/sbin/xfs_io`. `objdump -T` lists
  `pwrite`, `pwritev` and `pwritev2` among its undefined (libc) symbols.
- `common/filter:_filter_xfs_io_unique` (xfstests v2026.05.17):
  `common/filter:common_line_filter`, which is perl, piped into
  `common/filter:_filter_xfs_io`, which is `sed`. sed is Alpine's GNU sed
  4.9-r2.

No busybox applet runs in the step. The image puts busybox at
`/bin/busybox` "with a link for every applet that no Alpine package
supplies" (the module docstring of
`test/qemu/scripts/mkxfstests_rootfs.py`;
`test/qemu/scripts/mkxfstests_rootfs.py:stage_busybox` skips every name
already in `bin`, `sbin`, `usr/bin` or `usr/sbin`). bash, perl, sed and
xfsprogs are all Alpine packages of the `alpine_xfstests_tools` repository
that `MODULE.bazel` declares.

xfs_io writes the data, through libc. Alpine's musl is
`root/lib/ld-musl-x86_64.so.1` of `alpine_xfstests_tools`, disassembled
with the host's objdump. It shows this in
[musl-1.2.6-r3-pwrite.objdump.log](captures/musl-1.2.6-r3-pwrite.objdump.log):

```text
   6bad3:	6a 20                	push   $0x20
   6bad5:	bf 48 01 00 00       	mov    $0x148,%edi
   ...
   6bae5:	e8 4c ab ff ff       	call   66636 <tcsetwinsize+0x10f>
   6baea:	5e                   	pop    %rsi
   6baeb:	5f                   	pop    %rdi
   6baec:	83 f8 a1             	cmp    $0xffffffa1,%eax
   6baef:	74 0f                	je     6bb00 <pwrite+0x6e>
   6baf1:	83 f8 da             	cmp    $0xffffffda,%eax
   6baf4:	74 0a                	je     6bb00 <pwrite+0x6e>
   ...
   6bb02:	be 03 00 00 00       	mov    $0x3,%esi
   6bb07:	89 ef                	mov    %ebp,%edi
   6bb09:	e8 5e 6e fd ff       	call   4296c <fcntl>
   6bb0e:	f6 c4 04             	test   $0x4,%ah
   6bb11:	75 36                	jne    6bb49 <pwrite+0xb7>
   ...
   6bb28:	bf 12 00 00 00       	mov    $0x12,%edi
```

Reading the excerpt:

- Syscall 0x148 is 328, which is `pwritev2` in
  `arch/x86/entry/syscalls/syscall_64.tbl` (Linux v7.3-rc7: "328 64
  pwritev2 sys_pwritev2"). It is called with one iovec and the flag 0x20,
  which is `include/uapi/linux/fs.h:RWF_NOAPPEND` ("per-IO negation of
  O_APPEND").
- If the call fails with -95 (`EOPNOTSUPP`) or -38 (`ENOSYS`), the code
  runs `fcntl(fd, F_GETFL)`. On an `O_APPEND` fd (0x400) it returns
  `EOPNOTSUPP`; otherwise it calls syscall 0x12, `pwrite64`.

musl's `pwritev` does the same with the caller's iovec count
([capture](captures/musl-1.2.6-r3-pwritev.objdump.log): `push $0x20`,
`mov $0x148,%edi`, and the fallback to 0x128, which is 296, `pwritev`).
musl's `pwritev2` adds nothing: it passes the caller's flags through, and
with flags 0 it calls plain `pwritev` (0x128)
([capture](captures/musl-1.2.6-r3-pwritev2.objdump.log)).

On the kernel side, `include/linux/fs.h:kiocb_set_rw_flags` (Linux
v7.3-rc7) clears the append:

```c
	if ((flags & RWF_NOAPPEND) && (ki->ki_flags & IOCB_APPEND)) {
		if (IS_APPEND(file_inode(ki->ki_filp)))
			return -EPERM;
		ki->ki_flags &= ~IOCB_APPEND;
	}
```

So a musl `pwrite` or `pwritev` on an `O_APPEND` fd writes at the offset it
is given, on any file system. xfsprogs' `io/pwrite.c` was not read
(git.kernel.org answered 403), so the call xfs_io makes for
`pwrite -S 0x61 0 10` is not confirmed from source. If it were `pwritev2`
with flags 0, the kernel would append and the test would pass. That it
fails natively rules this call out.

## (b) busybox 1.37.0-r31 to r32

Not read: the aports history. Every page asked for answered HTTP 403:

- https://gitlab.alpinelinux.org/alpine/aports/-/commits/3.24-stable/main/busybox
- https://gitlab.alpinelinux.org/alpine/aports/-/commits/master/main/busybox
- https://gitlab.alpinelinux.org/alpine/aports/-/raw/3.24-stable/main/busybox/APKBUILD
- https://git.alpinelinux.org/aports/log/main/busybox?h=3.24-stable

What was read: https://pkgs.alpinelinux.org/package/v3.24/main/x86_64/busybox
(HTTP 200) shows 1.37.0-r32, built 2026-12-01 09:54:04 (no time zone given),
from commit b52cea3aa8201f39769a614bd1a3d422eafc8a1c. The page does not show
the diff.

The diff no longer matters for this failure. No busybox applet runs in the
Append step (see (a)). The linux-virt A/B in the table (kernel and modules)
kept busybox at r32, yet dcfs passes on 6.18.65 and fails on 6.18.66, and
native fails on both.

## (c) Linux 6.18.65 to 6.18.66

The source is the stable changelog,
https://cdn.kernel.org/pub/linux/kernel/v6.x/ChangeLog-6.18.66. It was
fetched again on 2026-12-03 with `curl`: HTTP 200, 1,691,025 bytes,
last modified Mon, 30 Nov 2026 12:10:21 GMT
([headers](captures/changelog-6.18.66-fetch.log)). Its sha256 is
`5f7cc688fd1f27e2213b5a4e6332e4171af7f5a73b843e150e99d61301b7951a`, the
same as that of the copy an earlier run in this lane downloaded on
2026-12-02 and first searched
([capture](captures/changelog-6.18.66-sha256.log)). It holds 986 commits.

Searching it for `O_APPEND`, `IOCB_APPEND`, `RWF_`, `kiocb`,
`generic_write_checks`, `f_iocb_flags`, `read_write.c`, `ki_pos`, `i_size`
and `pwrite` matches six commits
([capture](captures/changelog-6.18.66-search.log): each commit's header
lines, then its matching lines, with line numbers in the changelog). Four
match only on the words `i_size` or `pwrite` and are not about append
(`default_llseek()`, `import_iovec()`, GPT partitions, btrfs fiemap). Two
are about append (the first is quoted whole in
[this capture](captures/changelog-6.18.66-dcd0f4b14395.log)):

- **dcd0f4b14395ad9a0e102d8da5d2765d17e43ed0**, "backing-file: pass
  RWF_NOAPPEND to synchronous writes" (upstream afa735786a89): "pwritev2()
  with RWF_NOAPPEND ignores the offset and appends the data on an overlayfs
  or FUSE passthrough file that was opened with O_APPEND, and the call still
  returns success. ... For a synchronous write, do_backing_file_write_iter()
  calls vfs_iter_write(), which sets up a new kiocb for the backing file.
  That kiocb starts out with IOCB_APPEND set. vfs_iter_write() is only given
  the flags of the user's kiocb that are in BACKING_IOCB_MASK, and
  RWF_NOAPPEND is not one of them. ... Fix this by adding RWF_NOAPPEND to
  BACKING_IOCB_MASK." If dcfs's writes take passthrough, this is the dcfs
  half of the table. dcfs asks for
  passthrough (`dcfs/dir_cache_fs.cc:DirCacheFS::Init` sets
  `FUSE_CAP_PASSTHROUGH`, and `DirCacheFS::MakeBackingFile` gets a
  `backing_id` from `req.PassthroughOpen`), and it opens the backing file
  with the caller's `O_APPEND`: `DirCacheFS::OpenInode` keeps
  `fi.flags & (O_ACCMODE | O_APPEND)` and leaves `fi.direct_io` at 0.

  That a passthrough `pwritev2` is a synchronous write, read in Linux
  v7.3-rc7 (not 6.18.y):

  - `fs/read_write.c:sys_pwritev2` (`SYSCALL_DEFINE6(pwritev2, ...)`)
    calls `do_pwritev`, then `vfs_writev`, then `do_iter_readv_writev`.
    That function calls `init_sync_kiocb`, whose initializer leaves
    `ki_complete` zero (`include/linux/fs.h:init_sync_kiocb`), then
    `kiocb_set_rw_flags`, then the file's `write_iter`.
  - On a FUSE file, `fs/fuse/file.c:fuse_file_write_iter` calls
    `fuse_passthrough_write_iter` when the file has a passthrough backing
    file and is neither DAX nor `FOPEN_DIRECT_IO`. That function
    (`fs/fuse/passthrough.c:fuse_passthrough_write_iter`) calls
    `backing_file_write_iter` with `iocb->ki_flags`.
  - `fs/backing-file.c:do_backing_file_write_iter` tests
    `is_sync_kiocb(iocb)`, which is `ki_complete == NULL`
    (`include/linux/fs.h:is_sync_kiocb`). On that branch it calls
    `vfs_iter_write` with `iocb_to_rw_flags(flags)`, which keeps only the
    bits of `fs/backing-file.c:BACKING_IOCB_MASK`:
    `(IOCB_NOWAIT | IOCB_HIPRI | IOCB_DSYNC | IOCB_SYNC | IOCB_APPEND)`,
    without the flag, so this tree predates the fix. The asynchronous
    branch sets the new kiocb's `ki_flags` to the caller's flags instead.

  Not read: the same functions in 6.18.y, and the commit's 6.18.y diff;
  only its changelog message was read. The captures do not show whether
  the kernel granted dcfs passthrough in these runs (`DirCacheFS::Init`
  logs it, but that log is not in the test output). If
  it was not granted, the write took `DirCacheFS::Write` (see
  "Left unknown"), and this commit would not explain the dcfs half.

  The one number in the captures that bears on the grant is in the `COST`
  line, the same in both dcfs runs:
  `dcfs_writes=6 dcfs_write_bytes=8192`. These are not FUSE WRITE requests. They are the
  block I/O charged to the cgroup of the processes that run dcfs's code,
  read from its `io.stat` (`test/qemu/guest/cost_lib.sh:cost_cgroup_io`;
  `test/qemu/README.md`, "I/O of the disks"). That dcfs wrote anything
  fits the `DirCacheFS::Write` path, and so counts against passthrough.
  But generic/130 asks for more than 6.5 MB of writes (one `pwrite`
  alone is 6,553,600 bytes), and only 8,192 bytes were charged to dcfs.
  Whether writeback of pages that dcfs would dirty through its backing fd
  is charged to its cgroup was not checked, nor what dcfs's 6 writes were.
  So the counter does not settle the question; it stays open evidence
  against the hypothesis until a run logs the grant.
- b41dab714052, "coda: honor the append state of each write": this touches
  coda only.

No other commit about append matched. The changelog shows commit messages,
not diffs, so a commit whose message names none of these terms would not
have been found.
The linux-virt A/B shows that native ext4 behaves the same on both
kernels, so no such commit changes the native result. For the dcfs result,
an unmatched commit acting with or instead of dcd0f4b14395 is not ruled
out.

## (d) The split

A busybox applet swap does not apply, because no applet runs in the step.
The split that separates the two packages is the linux-virt swap above: it
moves the kernel and its modules together and keeps busybox r32 and the
rest of the userland. coreutils was not needed for it.

## Corrections to report.md

- report.md says the newer packages came with "the fetch of 2026-12-01
  21:34". Output bases on this machine first show linux-virt 6.18.66-r0 in a
  fetch of 2026-12-01 00:02, still with busybox-static 1.37.0-r31. busybox
  r32 first shows in a fetch of 05:13 (the mtimes of each base's
  `resolved.json`).
- report.md says "Which of the two packages causes it, and the change in it,
  is not yet named". The linux-virt swap changed only the dcfs result, and
  a kernel change that would explain it is named above, as a hypothesis.
  The native failure is musl's. musl did not move: it is 1.2.6-r3 in the
  bases fetched 2026-11-24, 2026-11-30 and 2026-12-01.
- The exclusion commit d0b93c56b has the subject "exclude generic/130, it
  fails natively on 6.18.66". It also fails natively on 6.18.65.

## Left unknown

- Which musl release first sent `RWF_NOAPPEND` from `pwrite`, and its
  commit. git.musl-libc.org and musl.libc.org timed out, and the bminor/musl
  GitHub mirror answered 404. Whether native generic/130 ever passed in this
  guest was not checked against an older musl.
- The call xfs_io 7.0.1 makes (see (a)): source not read.
- Behaviour under glibc was not run. The guest has no glibc userland.
- The 6.18.y diff of dcd0f4b14395 was not read, nor the 6.18.y
  passthrough write path. The synchronous path under (c) was read in
  v7.3-rc7 only.
- Whether dcfs was granted passthrough in these runs: its log line is not
  in the captures, and their `dcfs_writes=6` counts against it (see (c)).
  A rerun that keeps dcfs's `FUSE_CAP_PASSTHROUGH` log line would settle
  it; none was made.
- Whether the kernel image or the modules of linux-virt (`fuse.ko` among
  them) carry the change: the A/B swaps both together. In Linux v7.3-rc7,
  `fs/Makefile` builds `backing-file.o` only under `CONFIG_FS_STACK`, which
  `fs/Kconfig` declares as a `bool`, so the fixed file would sit in the
  image, not in `fuse.ko`. That was not checked in 6.18.y or in Alpine's
  config.
- One question for dcfs is outside this step and untested. In the fallback,
  non-passthrough path (`dcfs/dir_cache_fs.cc:DirCacheFS::Write`, reached
  only when passthrough was not granted), the backing fd is opened with the
  caller's `O_APPEND` too. A `pwritev2(RWF_NOAPPEND)` there would arrive as
  a WRITE at an offset, and the write to an `O_APPEND` backing fd could
  append where native writes at the offset. Nothing here runs that path.

## An upstream report

None is due to the kernel: 6.18.66 fixed a bug rather than adding one. If one
were sent to fstests (none is: russ, 2026-12-01, nothing is sent), it would
say the following. The Append test of generic/130 expects
`xfs_io -a -c "pwrite ..."` to append. Under a libc whose `pwrite` passes
`RWF_NOAPPEND` (musl 1.2.6 as Alpine v3.24 builds it), the data goes to the
offset, so the test fails on every file system, and on overlayfs and FUSE
passthrough too from the backing-file fix (afa735786a89) on. The report
would carry the diff, the musl disassembly and the kernel versions above.
