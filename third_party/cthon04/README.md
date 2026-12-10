# cthon04 (pinned): the lock tests of the Connectathon NFS test suite

The C++ port is recorded in `docs/plan/followups/F1353.tsv`. The plan is
to replace the hand-written lock tests with the standard lock suite of
the Connectathon NFS testsuite and run its
lock group (`lock/tlock.c`, built three ways by `lock/Makefile`: `tlock`,
`tlocklfs`, `tlock64`) per test, per backing file system and per mount
against dcfs -- directly and over NFSv3 and NFSv4.0 with locking on --
and on the plain backing, so a failure of the server stack (knfsd, lockd,
statd) can be told from one of ours. None of the hand-written tests is
replaced yet, and only tlock1 on ext4 is wired, as one target per mount.
dcfs sets no
FUSE_POSIX_LOCKS or FUSE_FLOCK_LOCKS, so the kernel keeps every lock
locally per dcfs mount (Linux v6.18.0: `fs/fuse/file.c:fuse_file_lock`
and `fs/fuse/file.c:fuse_file_flock`); knfsd and lockd (NFSv3 NLM) lock
on those local locks, and for FUSE files lockd turns a blocking lock into
a try (`fs/lockd/svclock.c:nlmsvc_lock`), so the tests assert order of
events.

## Pin

The master commit 86a4501a6e1e415844dc632894a85a5253cc1505 of
git.linux-nfs.org/projects/steved/cthon04.git, fetched from its official
GitHub mirror linux-nfs/cthon04. The origin serves no tarball (its cgit
has snapshots disabled), so the pin is the mirror's archive of that
commit. Why this commit: it is the origin's master HEAD, the repository
has no tags, and the lock tests we run need nothing newer. Why the mirror:
on 2026-12-03 `git ls-remote` of the origin
(`git://git.linux-nfs.org/projects/steved/cthon04.git`) and of the mirror
(`https://github.com/linux-nfs/cthon04`) gave the same HEAD, 86a4501a,
and the archive's extracted tree is identical to `git archive` of the
origin commit (checked 2026-11-28). russ, 2026-12-03, relayed by Brooks
and recorded in row F1353: "You can keep the cthon04 mirror since it's
official. Official mirrors are fine." Declared in `MODULE.bazel`
(`http_archive` `cthon04`):

- **URL** `https://github.com/linux-nfs/cthon04/archive/86a4501a6e1e415844dc632894a85a5253cc1505.tar.gz`
- **Integrity** `sha256-u9fxP6Jrkr2NtHOu2cwwQKSQMxx1pbOnfgHDE1CV2Xs=` (as in
  `MODULE.bazel`); the hex sha256 is
  `bbd7f13fa26b92bd8db473aed9cc3040a490331c75a5b3a77e01c3135095d97b`.
- **How the sha256 was obtained** downloaded the archive from the URL and
  ran `sha256sum`, on 2026-11-28; Bazel verifies it on every fetch.

## Updating the pin

1. Pick a newer origin commit the mirror carries (compare the two
   `git ls-remote` HEADs as above; the origin has no tags) and set `url`
   and `strip_prefix` of the `http_archive` in `MODULE.bazel`.
2. Download the archive, hash it (`sha256sum`, then base64 for
   `integrity`) and set `integrity`; verify the extracted tree is
   identical to `git archive` of the origin commit.
3. In this file's "Pin" section, set the commit id, the URL, both forms
   of the hash and the date.
4. Re-read `LICENSE.md` at the new commit (the "Licence" section below
   says what was read), and check that the test ids in this README's map
   and the cthon04 guest targets still name tests the pinned `lock/tlock.c`
   defines and that
   `lock/Makefile`'s three compile lines are unchanged.
5. Build `@cthon04//:all` and re-run the cthon04 guest targets
   (`//test/qemu:cthon04_tlock*_ext4_*`).
6. Update `tools/sbom/pins.json` only if its extraction rule needs it (it
   reads `strip_prefix`).

## Licence

The pinned tree is dual-licensed BSD-2-Clause OR GPL-2.0-only (`LICENSE.md` at
the pin: the recipient may use it under either; the historical SCCS tags name
it "Connectathon Testsuite"). Both are allowed for this repository
(docs/licenses.md). The ruling, russ, 2026-11-28, relayed by Main and recorded
in row F1353 (`docs/plan/followups/F1353.tsv`): "cthon04 is allowed. Both its
potential licenses are allowed for us". Test-only: the three lock programs are
built as guest binaries and are never linked into a shipped binary;
tools/licenses.json declares the repository and `//tools:gpl_link_test` keeps
it so (docs/rules/licenses/gpl-no-linking.md).

## Contents

- `BUILD.bazel`: the package marker. MODULE.bazel's http_archive names
  the overlay as `//third_party/cthon04:BUILD.cthon04`, which is a label
  and so needs this directory to be a package.
- `BUILD.cthon04`: the Bazel overlay for `@cthon04`: `lock/Makefile`'s
  three compiles of `lock/tlock.c` as one `cc_binary` each, all
  `testonly`; the "Build" section below carries the Makefile's own lines
  and why the libtirpc flags are dropped.

## Build

The upstream build is not run as an action: `lock/` has no
configure step and no generated headers -- its configuration is
`tests.init`, the file `lock/Makefile` includes -- and each program is
one compile line there, translated by `BUILD.cthon04`. `lock/Makefile`'s
own lines, and the `tests.init` (Linux, glibc > 2.26 section) CFLAGS they
come from:

```make
tlock:     $(CC) $(CFLAGS) -o tlock tlock.c $(LIBS)          # native
tlocklfs:  $(CC) $(CFLAGS) -DLF_SUMMIT -o tlocklfs tlock.c   # LFS
tlock64:   $(CC) $(CFLAGS) -DLF_SUMMIT -DLARGE_LOCKS -o tlock64 tlock.c

CFLAGS=-DLINUX -DHAVE_SOCKLEN_T -DGLIBC=22 -DMMAP -DSTDARG
CFLAGS+=`pkg-config --cflags libtirpc`   LIBS=`pkg-config --libs libtirpc`
```

The libtirpc flags are dropped: pkg-config is not in this build and
`lock/` needs none of it (`tlock.c` includes no `<rpc/*>` header;
`lock/Makefile`'s own LIBS is `-lm`). Of the kept defines `tlock.c` reads
`MMAP` (test13, the mmap and lock semantics, runs) and `STDARG`
(`comment()` is varargs); `LINUX`, `HAVE_SOCKLEN_T` and `GLIBC=22` are
carried because `tests.init` compiles `lock/` with them, not because
`tlock.c` reads them. `lock/Makefile`'s LOCKTESTS on Linux is `tlocklfs
tlock64`, but `tlock` is built too (`lock/Makefile`'s `all` builds all
three) so the planned catalogue can run the lock tests under each of the three
builds' overflow errnos; on this 64-bit guest all three have a 64-bit
`off_t`, so 32-bit offset behaviour is not covered.

## The map: what each lock test asserts

Read from the pinned `lock/tlock.c`; the guest test's header
(`test/qemu/guest/cthon04_test.h`) points here for the checks, the Why above
for the locking reasoning. A cell is one numbered test on one mount, run twice
in one guest -- on the plain backing and through dcfs -- with each of the three
binaries, so six runs per cell. The plan is for every test to run on all three
mounts, the local one and the NFSv3 and NFSv4.0 client mounts; only tlock1 runs
so far, on ext4 backing. Regions below are [offset, length], where END is to
end of file (the source's END, a length of 0). "Denied" is EACCES in all three
builds, since SVR4 is not defined and tlock.c's denied_err is EACCES; the
builds differ only in the overflow errno: all three have a 64-bit `off_t` and
maxeof 2^63-1 on this guest (`_FILE_OFFSET_BITS` 32 still gives a 64-bit
`off_t` on x86_64 glibc; `lock/tlock.c` takes maxeof from `sizeof(off_t)`), and
the expected errno is EINVAL for `tlock` and EOVERFLOW for `tlocklfs` and
`tlock64` (`LF_SUMMIT`). `tlock64`'s Makefile purpose is 64-bit offsets on a
32-bit OS; 32-bit offset behaviour is not covered. The test passes only `-t N
<dir>`, so each cell runs exactly one numbered test; the NFSv2 `-v 2` and the
CIFS `-c` (which also excludes tlock10) are not covered. Where a lock contends
(tlock7's child), the client's blocking lock is a retry loop over both NFS
mounts, so the test asserts order of events, not a blocked call. Over nfs3,
lockd turns a blocking lock into a try for FUSE files and answers that the lock
is blocked (`fs/lockd/svclock.c:nlmsvc_lock`), and the client waits and asks
again (`fs/lockd/clntproc.c:nlmclnt_lock`). Over nfs4, lockd takes no part: the
lock is the protocol's own LOCK operation. NFSv4.0 has no sessions, so nfsd
tries the lock rather than queueing it (`fs/nfsd/nfs4state.c:nfsd4_lock`), and
its OPEN never offers lock notification
(`fs/nfsd/nfs4state.c:nfsd4_process_open2`), so the client retries a denied
blocking lock itself, waiting 1 s, doubling up to 30 s
(`fs/nfs/nfs4proc.c:nfs4_retry_setlk_simple`; all Linux v6.18.0).

- tlock1, "Test regions of an unlocked file.": F_TEST succeeds on
  [0,1], [0,END], [0,maxeof], [1,1], [1,END], [1,maxeof], [maxeof,1] and
  [maxeof,END]; [maxeof,maxeof] fails with the overflow errno. A mismatch
  warns: a passing guest run shows only the
  `tlock` warning ("Expected EINVAL, returned EOVERFLOW"); `tlocklfs` and
  `tlock64` expect EOVERFLOW and pass silently. The only one wired as a
  target so far.
- tlock2, "Try to lock the whole file.": the parent holds a whole-file
  lock (F_TLOCK [0,END]); the child's F_TEST is denied on [0,1], [0,END],
  [0,maxeof], [1,1], [1,END], [1,maxeof], [maxeof,1] and [maxeof,END];
  [maxeof,maxeof] fails with the overflow errno, warning only if it differs
  from the build's expectation, as in tlock1.
- tlock3, "Try to lock just the 1st byte.": the parent locks [0,1]; the
  child is denied on [0,1] and [0,END], and passes on [1,1] and [1,END].
- tlock4, "Try to lock the 2nd byte, test around it.": the parent locks
  [1,1]; the child passes on [0,1], is denied on [0,2], [0,END], [1,1],
  [1,2] and [1,END], and passes on [2,1], [2,2] and [2,END].
- tlock5, "Try to lock 1st and 2nd bytes, test around them.": the parent
  locks [0,1] and [2,1]; the child is denied on [0,1], [0,2], [0,END],
  [1,2], [1,END], [2,1], [2,2] and [2,END], and passes on the gap [1,1]
  and on [3,1], [3,2] and [3,END].
- tlock6, "Try to lock the MAXEOF byte.": the parent locks [maxeof,1];
  the child passes on [maxeof-1,1], is denied on [maxeof-1,2],
  [maxeof-1,END], [maxeof,1] and [maxeof,END], and gets the overflow or
  EINVAL warning on [maxeof,2] and on every region starting at maxeof+1.
- tlock7, "Test parent/child mutual exclusion.": a region from
  pagesize-4, length 9, crosses a page boundary; the parent locks it and
  writes "aaaa eh" (7 bytes), the child's blocking F_LOCK must not
  proceed (the parent reads its own data back after the wait), the parent
  unlocks, the child writes "bebebebeb" (9 bytes) and unlocks, and the
  parent's blocking F_LOCK must now succeed and read the child's data.
  The only test that asserts order of events through a blocking lock.
- tlock8, "Rate test performing lock/unlock cycles.": 1000 F_LOCK/F_ULOCK
  cycles on [0,1], reported as lpm; a failed cycle is counted but the
  process still exits 0, so the cell cannot fail on the rate.
- tlock9, "Test mandatory locking (LAI NFS client).": the parent opens
  the file 02666 (setgid, world-writable), locks [0,4] and writes "aaaa";
  the child, with a plain open, writes "bbbb" without locking and must
  block, so the parent reads "aaaa" back; after the unlock the parent
  reads "bbbb". Not covered: mandatory locking needs both a mand-mounted
  file system and a file with the set-group-ID bit set and group execute
  cleared, and "is no longer supported at all in Linux 5.15 and above"
  (fcntl(2), Linux man-pages 6.7, "Mandatory locking"). 02666 (tlock.c's
  `MANDMODES`, group `rw-`) meets the file's condition; the test cannot
  pass because the guest kernel, 6.18, has no mandatory locking (and the
  backing is not mand-mounted), so the child's write is not blocked. It
  tests the LAI NFS client's server-side enforcement.
- tlock10, "Make sure a locked region is split properly.": the parent
  locks [0,3] and unlocks [1,1], splitting it into [0,1] and [2,1]; the
  child is denied on [0,1] and [2,1] and passes on the gap [1,1] and on
  [3,END]; the parent unlocks the halves one at a time and the child sees
  [0,3] lockable; the parent re-locks [1,3] and unlocks [2,1], splitting
  it into [1,1] and [3,1], and the child is denied on [1,1] and [3,1]
  and passes on [0,1], [2,1] and [4,END].
- tlock11, "Make sure close() releases the process's locks.": the parent
  dups its fd, locks the whole file (to-EOF) and closes the original fd,
  leaving the dup open; the child, in a separate open, must acquire a
  conflicting whole-file try-lock (repeated after re-lock and close, with
  the file non-empty). tlock.c locks with `lockf()` and `fcntl`
  `F_SETLK`/`F_SETLKW`, POSIX record locks, which are associated with
  the process: "If a process closes any file descriptor referring to a
  file, then all of the process's locks on that file are released,
  regardless of the file descriptor(s) on which the locks were obtained"
  (fcntl(2), Linux man-pages 6.7). So closing the original fd releases
  the parent's lock though the dup stays open, which is what the child's
  try-lock checks.
- tlock12, "Signalled process should release locks.": the child forks a
  subchild that locks the whole file (to-EOF) and sleeps; the parent
  kills it with SIGINT and, after the wait, must acquire a conflicting
  whole-file try-lock. The to-EOF lock conflicts with the parent's even
  though the file is empty, so release-on-death is really exercised; over
  nfs3 the client must send lockd an NLM UNLOCK
  (`fs/lockd/clntproc.c:nlmclnt_unlock`), and over nfs4 the server a
  LOCKU (`fs/nfs/nfs4proc.c:nfs4_proc_unlck`, Linux v6.18.0).
- tlock13, "Check locking and mmap semantics.": the parent locks a
  non-page-aligned region, from mappedlen-2 to end of file, and expects
  the mmap to fail EAGAIN (a warning -- the source calls it "arguably not
  an interoperability problem"); after the unlock the mmap must succeed
  and a second lock must fail with the first mmap's errno (or succeed if
  it did). Not covered: Linux does not fail the mmap of a locked file, so
  a tlock13 cell is expected, from reading `tlock.c`, to pass with the
  warning on all three mounts (no tlock13 cell exists yet); the EAGAIN
  behaviour is the Connectathon server's.
- tlock14, "Rate test performing I/O on unlocked and locked file.":
  write and read a 256 KB file 10 times unlocked, lock the whole file,
  repeat, unlock; the throughput is reported, not asserted, and only the
  whole-file lock and unlock are FATAL.
- tlock15, "Test 2nd open and I/O after lock and close.": single-process
  (the child returns at once); the second open must succeed, the blocking
  whole-file F_LOCK and F_ULOCK must succeed, and after closing the first
  fd a fresh open writes and reads the data back while the second open
  still holds the file.
