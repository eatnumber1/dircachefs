# xfstests (pinned): fsstress, fsx, replay-log and the generic tests

Why (step 17.1): the generic tests are the standard file system conformance
suite; `test/qemu/guest/dcfs_xfstests_main.cc` runs them against dcfs on each backing
file system (the `xfstests_*` QEMU tests, "The runtime" below).

Why (steps 11.2b and 12.14): `fsstress` (random concurrent namespace and data operations) and `fsx`
(data, size and mmap correctness) are the standard file system stress tools;
the `stress_*` QEMU tests run them against dcfs and compare the cache with the
backing file system afterwards (`test/qemu/guest/stress_test.cc`, plan step 11.2b).
`replay-log` (from `src/log-writes/`) replays a dm-log-writes log onto a
device; `sqlite_durability_test` uses it to bring its replay device to each
FLUSH of the cache disk's log (`test/qemu/guest/sqlite_durability_test.cc`, plan
step 12.14).
xfstests is GPL-2.0: it is fetched and built by Bazel as a test-only
dependency and its code is never copied into this repository.

What is here:

- `helpers.bzl` and `BUILD.xfstests`: the programs of `src/` and `ltp/` the
  generic tests run, built from the pinned sources (`XFSTESTS_HELPERS`; the
  comment there says which were left out and why). `:scripts` is `check`,
  `common/`, `tests/generic/` and the shell and awk helpers of `src/`.
- `0001-dcfs-guest.patch`: changes to the pinned xfstests, each with the reason
  in a comment: `_fs_type` reports a FUSE file system with a subtype
  (`fuse.dcfs`) as `fuse`, which is what `init_rc` compares with `FSTYP`; and
  `check` writes the OOM score, in its two places, with `printf`, not `echo`
  (the guest's bash is musl's, whose `echo` makes two `write` calls, the
  second of a newline, which `/proc/<pid>/oom_score_adj` answers with EINVAL
  and bash reports on the test's stderr); and `ltp/fsstress.c` prints the
  result of an `aread` or `awrite` as `(res=N)` in its brackets, as the
  io_uring operations do (a failed libaio operation has a negative `res` and
  a `res2` of 0, so the number it printed read as success;
  `guest/stress_checks.cc` takes the errno from `res`); and generic/417 waits
  for `src/multi_open_unlink` to say (its new `-r`: "ready" on stdout, read
  through a FIFO) that all its files are created and unlinked before it shuts
  the filesystem down, not a fixed three seconds, which a slow run outlasted:
  the shutdown then caught a file created and not yet unlinked, real on the
  backing, which the next round found ("already exists"); and generic/705
  runs `filefrag` on the backing file (the same path below `SCRATCH_DEV`, the
  directory of the native mount dcfs serves, which the mount wrapper mounts
  again after the shutdown), not on the dcfs mount: FUSE has no `->fiemap`, so
  `filefrag` there says "0 extents found" of every file, and the test, which
  checks the extents of the files with a size after the shutdown, failed
  whenever a slow run (a sanitizer build) had some persisted before it; and
  generic/622, on a FUSE mount, wants its case "lazytime atime update is
  persisted by syncfs" to fail (`syncfs(2)` of a dcfs mount does not reach the
  backing filesystem: README.md, "Limitations"), so that its other 17 cases
  still decide. The access time is written all the same when the read's close
  drops the backing inode's last reference (`fs/inode.c:iput`); a name in the
  backing's dentry cache, which a listing or a lookup puts there, keeps it; and
  `src/t_truncate_cmtime.c` (generic/313) compares whole stamps, nanoseconds
  included, not seconds: the kernel's coarse clock lags by up to a tick, so a
  stamp taken after `sleep(1)` can have the second of the one before it (row
  F3007).

- `BUILD.xfstests`: the Bazel overlay for `@xfstests`. The autoconf build is
  not used; `config.h` is written by hand for Linux and glibc. `ltp/fsstress.c`
  and `ltp/fsx.c`, and (step 17.1) the helper programs of `src/` and `src/vfs/`
  the generic tests run (`helpers.bzl`), are built, statically linked
  (dynamically under a sanitizer, like pjdfstest), all `testonly`.
- `shim/xfs/xfs.h` and `shim/xfs/xqm.h` (`//third_party/xfstests:xfs_shim`):
  our own stand-ins for xfsprogs' `<xfs/xfs.h>`, which `fsstress.c` and
  `fsx.c` need for the XFS ioctl structures (taken from the pinned xfsprogs'
  `<xfs/xfs_fs.h>`, not restated here), `xfsctl()` and `getopt_long`, and
  `<xfs/xqm.h>`, which `src/feature.c` takes the quota flags from.
- `//third_party/xfstests:dev_files`: the static libraries (libacl, libattr,
  gdbm and its ndbm compatibility library) and headers that link
  `src/t_immutable` and `src/dbtest`, taken from the Debian -dev packages of
  the `trixie_xfstests_build` set (`third_party/debian`). The set has a tree
  of its own, so none of it is in the guest image. `src/t_immutable` is built
  against xfsprogs' own headers and libhandle, built from the pinned source
  (`third_party/xfsprogs`), not the shim.

## The runtime (step 17.1)

`test/qemu/guest/dcfs_xfstests_main.cc` runs the generic tests against dcfs in a QEMU
guest. The pinned xfstests needs bash, GNU userland, util-linux's `mount` and
`findmnt`, perl and `xfs_io`, and about 100 MB of helper programs, which is
far more than the busybox initramfs every other test boots (it would sit in
the guest's tmpfs). The runtime is therefore a root file system image,
`//test/qemu:xfstests_rootfs` (`mkguest_rootfs`), that
`guest/init` mounts and chroots into, the way the NFS test runs in its Debian
image (`qemu_test`'s `rootfs`). Every part comes through Bazel:

- the **Debian packages** of `@trixie_xfstests` (`MODULE.bazel`, pinned to
  one snapshot, `third_party/debian/README.md`): bash,
  coreutils, util-linux (`mount`, `umount`, `findmnt`, `mkswap`, `fallocate`,
  ...), grep, sed, gawk, findutils, diffutils, attr, acl, e2fsprogs' `chattr`
  and `lsattr`, bc, perl, fio, xfsprogs (`xfs_io` and the `mkfs`/`xfs_db`
  family), btrfs-progs and the libraries they link. They are listed by name,
  not resolved with their dependencies, because `xfsprogs-extra` depends on
  python3 (24 MB, for `xfs_scrub_all`);
  `//third_party/debian:trixie_xfstests_closure_test` checks that every
  library the programs need is in the list;
- **xfstests' own files** from the `@xfstests` pin: `check`, `common/`,
  `tests/generic/` (with the `group.list` that `tools/mkgroupfile` would write,
  made from each test's `_begin_fstest` line), the scripts of `src/`, and the
  programs of `src/`, `src/vfs/` and `ltp/` that `BUILD.xfstests` builds
  (`helpers.bzl` lists them);
- busybox (for the applets no Debian package supplies, `sh` among them), a
  `mount` that gives every FUSE mount of the guest its `cache_db`
  (named after the source directory), and `nosuid` on the backing when the
  test asks for it (`mount -t fuse.dcfs` is what
  xfstests runs for `FSTYP=fuse`, `FUSE_SUBTYP=.dcfs`; a few tests mount with
  `-t fuse`, or with options of their own); a `umount` that takes the source
  of a dcfs mount (a directory since step 15.11, which umount(8) would take
  for a mount point) for its mount point and runs Debian's `umount -c`, which
  runs `/sbin/umount.fuse.dcfs` (step 15.6b), which returns when the daemon
  has exited (the guest mounts fusectl, which the helper asks whether the
  unmount ended the superblock), so xfstests' remounts of the same device find
  the cache database free (generic runs are the helper's regression test).

The guest mounts `/dev/vda` and `/dev/vdb` natively (`/backing/test` and
`/backing/scratch`: dcfs serves a directory, step 15.11) and gives xfstests the
directory `fs` of each as `TEST_DEV` and `SCRATCH_DEV`, through dcfs (so the
backing file system, ext4, xfs or btrfs, is the matrix
variant's), puts the cache databases and `/tmp` on tmpfs (dcfs commits to its
database durably; on the image's disk each commit waited for the host), and
makes a new file system on the scratch device before each batch of tests (for
`FSTYP=fuse` xfstests only deletes the scratch files). `check` costs several
seconds of CPU before its first test in this guest, as much as most "not run"
tests take, so it is given ten tests at a time; the script reads its output a
line at a time and kills the test that has not finished 200 s after the
previous one did. The tests are those of group `auto` less
`test/qemu/guest/xfstests.excluded`, `xfstests.<fstype>.excluded` and the slow
tests (`xfstests.slow`, `xfstests.<fstype>.slow`: step 17.3), in six shards by
position (`guest/xfstests_<n>.sh`); each shard's outcomes are held to
`xfstests.<fstype>.expected_failures` and `xfstests.<fstype>.notrun`
(test/qemu/README.md, "xfstests (Phase 17)"). The shards are incompatible with
the sanitizer configurations (the same section says why).

## What is left out, and the tests it turns into "not run"

The first column is how many of the 738 tests that run were "not run" for the
reason, on the xfs run (the other backing file systems differ by a few). The
count was taken before libaio and liburing were built: 20 of its tests now run and pass on every backing file system, and 9 more now stop at
another reason (a scratch device that must be a block disk, a block size, and
the like), listed in `xfstests.<fstype>.notrun` with it. Most
are xfstests' own checks that the file system does not support something
(reflinks and dedupe: FUSE cannot forward the ioctls; fiemap; fcollapse and
the other fallocate modes; encryption, verity, shutdown, freezing, swap files,
quotas, idmapped mounts: README.md's limitations); the rest is the runtime:

| Not run | Reason | What would bring them back |
|---|---|---|
| 76 | `dmsetup`: the dm-flakey, dm-error and dm-thin tests put device-mapper targets under the scratch device, which a FUSE scratch file system cannot sit on | nothing: they cannot apply |
| 32 | `src/godown` was not built; it is since row F1442 (dcfs forwards `FS_IOC_SHUTDOWN`), and on ext4 and xfs 15 of the shutdown tests run; the others stop at another reason in `xfstests.<fstype>.notrun` (fiemap, a local or log device, log state, btime, a sized scratch). On btrfs all stop at "fuse does not support shutdown": the guest kernel's btrfs has no `FS_IOC_SHUTDOWN` (natively "btrfs does not support shutdown") | a kernel whose btrfs has the ioctl |
| 31 | `disk quotas not supported by this filesystem type: fuse`: the quota tools are installed (`quota` from Debian), and xfstests then stops at the file system type | nothing: dcfs has no quotas |
| 27 | xfstests cannot make a sized scratch file system for `FSTYP=fuse` (`_scratch_mkfs_sized`; generic/427 is one of them since the aio-dio-eof-race program is built) | nothing in this repository |
| 98 | the scratch device must be a block disk (`require /backing/scratch/fs to be valid block disk`, 94; `... to be local device`, 4); generic/299, 300, 627 and 703 are four of them since libaio and liburing are built | nothing: a directory under dcfs is not a block device (`guest/xfstests.skipped_reasons`) |
| 11 | `No verity support for fuse`: `fsverity` is installed | nothing: dcfs has no verity |
| 3 | `Dedupe not supported by scratch filesystem type: fuse`: `duperemove` is installed | nothing: FUSE cannot forward the dedupe ioctls |
| 1 | `accton` (generic/596): installed, but the guest kernel has no `CONFIG_BSD_PROCESS_ACCT` | the kernel option |

python3 (24 MB) is left out: only `xfs_scrub_all` and generic/746 (which is not
run on a FUSE file system anyway) use it.

`src/vfs/vfstest` is built without libcap, so the tests of capabilities in its
`--test-core` are skipped.

## What is turned off, and the coverage it loses

libaio (the registry module, 0.3.113.bcr.2, LGPL-2.1-or-later) and liburing
(2.14, MIT) are built, statically, into the test-only programs that need
them: the 16 programs of `src/aio-dio-regress/`, `ltp/aio-stress`,
`t_mmap_dio`, `uring_read_fault`, `src/feature` (-A, -R), fsstress (`aread`,
`awrite`, `afsync`, `uring_*`) and fsx (`-A`, `-U`), and `src/vfs/`. They are
never linked into dcfs. `btrfs_encoded_read` and `btrfs_encoded_write`
(liburing and btrfs headers) are still not built.

- libbtrfsutil: fsstress's btrfs subvolume and snapshot operations
  (`subvol_create`, `subvol_delete`, `snapshot`).
- xfsprogs' real headers: the XFS-only ioctls (bulkstat, resvsp, unresvsp,
  direct-I/O alignment query, XFS error injection) are issued through our
  shim and fail on dcfs, which implements no ioctl; the test sets the
  frequency of bulkstat, bulkstat1, resvsp and unresvsp to 0.

## Pin

Declared in `MODULE.bazel` (`http_archive` `xfstests`).

- **Tag** `v2026.05.17` of `github.com/kdave/xfstests` (a mirror of
  `git.kernel.org/pub/scm/fs/xfs/xfstests-dev.git`; the tag's commit is
  `ffc8bad17e5b2f56e48dbac43f7c5ae8ac368fe5`).
- **URL** `https://github.com/kdave/xfstests/archive/refs/tags/v2026.05.17.tar.gz`
- **Integrity** `sha256-N//Niuj3qKt4iBNwj2eun8XvzLzZPg+3/7niSy0W45M=` (as in
  `MODULE.bazel`); the hex sha256 is
  `37ffcd8ae8f7a8ab788813708f67ae9fc5efccbcd93e0fb7ffb9e24b2d16e393`.
- **How the sha256 was obtained** `curl -L` of the URL above and `sha256sum`
  of the file, on 2026-10-07 (step 11.2b); Bazel verifies it on every fetch.
  GitHub's archives of a tag are not guaranteed byte-stable forever: if a
  fetch fails the hash check, re-download, compare the extracted tree with
  the tag's commit, and update the hash.

## Updating the pin

1. Pick a newer tag (`git ls-remote --tags https://github.com/kdave/xfstests`)
   and set `url` and `strip_prefix` in `MODULE.bazel`, and the comment above
   the `http_archive` there.
2. Download the archive, hash it (`sha256sum`, then base64 for `integrity`)
   and set `integrity`.
3. In this file's "Pin" section, set the tag, the tag's commit id
   (`git ls-remote` above, the `^{}` line), the URL, both forms of the hash
   and the date.
4. Re-make `0001-dcfs-guest.patch`: apply it to the new tree (`patch -p1`),
   fix the hunks that no longer apply (each says why it exists), and check
   whether upstream fixed what a hunk works around (`_fs_type` for fuse
   subtypes, `check`'s OOM score writes).
5. Build with `tools/bazel build @xfstests//:all` (it includes `:replay-log`); a
   new tag may need more `HAVE_*` in `BUILD.xfstests`'s `config.h`, more
   declarations in the shim headers, and new programs in `src/Makefile` (compare
   its TARGETS and LINUX_TARGETS with `helpers.bzl`: add the ones that need
   nothing beyond libc, say in the README's table what the others cost).
6. Run `//test/qemu:stress_short_test_ext4`
   (the set of features fsx disables in `guest/stress_test.cc` may change),
   `//test/qemu:sqlite_durability_test` (replay-log's options) and the three
   xfstests suites
   (`xfstests_test_ext4`, `_xfs`, `_btrfs`). New tests change what runs: the
   gate then reports each test that is new in the group list as an unlisted
   failure or "not run"; list them with their reasons in
   `test/qemu/guest/xfstests.<fstype>.expected_failures` and `.notrun`
   (a failed shard names each with the reason to list), move tests that now take most of the limit to `xfstests.slow`,
   delete entries for tests that left the group, and run again. The shards are
   dealt by position, so adding or removing tests moves every later test to
   another shard: re-check the per-shard times (the summary line of each
   serial log) against the job's limit.
7. Update the version in `tools/sbom/pins.json` only if its extraction rule
   needs it (it reads `strip_prefix`).
