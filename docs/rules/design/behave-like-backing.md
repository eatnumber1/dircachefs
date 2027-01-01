---
id: rule-behave-like-backing
kind: local
mechanized: none
audience: [author, correctness]
strength: rule
section: behave-like-backing
order: 10
layout: block
title: Behave like the backing, only faster
index: code
index_order: 10
index_text: Behave like the backing, only faster: the same results, incremental and interruptible where the backing is (russ, 2026-10-17).
---

The result of a FUSE operation must match the result of the backing filesystem.
When the backing filesystem streams an answer, dcfs must stream the answer.
When a backing syscall is interruptible, the FUSE operation must be
interruptible. A guarantee of dcfs must match the guarantee of the backing
filesystem. dcfs must not make a backing syscall that the request does not
need. dcfs must cache each fetched fact. The design must record each divergence
from the backing filesystem with the reason.

<!-- background -->

The principle behind every operation: with dcfs out of the loop, what does
the backing filesystem do for this operation, over time? dcfs does that,
only faster. russ, 2026-10-10: "for each fuse operation, I prefer you
implement the same contract that the backing fs implements. If it's
ERANGE-on-races with the backing store, then ERANGE-on-races for us. If the
syscall is supposed to be atomic (like `rename`), then ours _must_ be
atomic (even if that means an infinite retry loop internally)." In
practice:

- **Same results.** Errnos, attributes, ordering rules and inode numbers
  are the backing's.
- **Incremental where the backing is incremental.** `getdents64` streams
  pages; dcfs's listing streams pages, and an interrupted or short batch is
  a valid result. A whole-directory snapshot is a different shape from the
  backing's, even when each answer it gives is correct.
- **Interruptible where the backing is.** A request the kernel can
  interrupt on the backing can be interrupted on dcfs ([requests are
  cancellable](/docs/rules/style/requests-cancellable.md)).
- **Partial results where the backing gives them.** A read interrupted
  after some bytes returns them; so does a listing.
- **Stream where the backing streams.** russ, 2026-10-17: "In general
  though, if the backing streams, we should stream."
- **Bounded, not small.** russ, 2026-10-17: "Bounded is not small. We don't
  need it to be small, we just need it to be bounded reasonably for the
  operation being done."
- **Fetch the minimum needed to serve the request; cache everything you
  fetched.** russ, 2026-10-17: "If the user asks for (hypothetically) just
  the execute bit of a file, we've got to write the file's entire stat
  struct. I wouldn't want you to cache only the X bit, I want you to cache
  all the information you now have on hand. Maybe it's better phrased as
  'fetch the minimum amount of information needed to serve the user's
  request, and cache the data you fetched'." Earlier the same day, on
  xattrs: "Cache each one as it's read. Don't prefetch all of them. ...
  except in the case of listxattrs then cache the keys as you see them."
  Minimal is measured in backing operations (which syscalls, how many),
  not bytes: a statx returns the whole struct and all of it is cached; a
  getdents64 page returns many names and all of them are recorded; but no
  syscall is made that the request does not need (no prefetching of other
  names or other xattrs, no eager probes). So xattr values are read one at
  a time as clients read them; listxattr's name list (one syscall returns
  it whole, with no offset: `fs/xattr.c` `listxattr`) is cached as
  returned; population does not prefetch xattrs. This also applies to
  lookups (russ, 2026-10-17): a lookup resolves one name and caches the
  answer. Nor does dcfs finish reading a directory after it has answered
  (russ, 2026-12-28: "No, read only what was asked"), though what nobody has
  read yet may wake the disk later. A directory completes only when a client
  reads its listing (to the end, once plan step 22.7 is whole).
- **Name limits are the backing's.** russ, 2026-10-17. NAME_MAX (255) is
  not the kernel's limit on a path component (`fs/readdir.c:151-153`:
  PATH_MAX is "the real kernel limit on a possible path component, not
  NAME_MAX"; FUSE allows `FUSE_NAME_MAX` = PATH_MAX - 1,
  `fs/fuse/fuse_i.h:45`), so dcfs imposes none of its own: it reads the
  source's `f_namelen` once (`fstatfs(2)`, `Context::name_max`), and a name
  longer than that skips the cache and is resolved alone on the backing,
  whatever the cache holds. A complete listing
  would answer ENOENT where the backing answers ENAMETOOLONG (pjdfstest
  `chmod/02.t`). On the supported backings `f_namelen` is the exact byte
  limit and lookup checks it before any I/O (Linux v7.3-rc7: ext4
  `fs/ext4/super.c:7012`, `fs/ext4/namei.c:1768-1769`; xfs
  `fs/xfs/xfs_super.c:982`, `fs/xfs/xfs_iops.c:322-323`; btrfs
  `fs/btrfs/super.c:1815`, `fs/btrfs/inode.c:6094-6095`), so no over-long
  name is ever present in the cache, and the ENAMETOOLONG answer is
  recorded nowhere (see "Bounded memory"). Supporting a filesystem whose
  lookup limit differs from its `f_namelen` (exfat reports a byte upper
  bound, 255 * 6, for a limit of 255 UTF-16 units) means revisiting this
  check.
- **No stronger and no weaker guarantees.** A guarantee the backing does
  not give is not given by dcfs either (a listing is not a snapshot: POSIX
  leaves entries added or removed during it unspecified), and a guarantee
  it gives is not lost (`rename` is atomic). Plan step 12.19 pins the
  non-guarantees so a model or a test notices a stronger dcfs.
- **A forwarded operation is answered as the backing answers it,** with
  the backing's own permission check and errors. russ, 2026-12-11, on
  `FS_IOC_SHUTDOWN`: "For filesystem shutdown on a dcfs mount, yes I want
  it. Behave like the backing." On `FITRIM` and the filesystem label
  ioctls: "yes I want them. Behave like the backing." All four are forwarded
  (`kForwardedIoctls` in `dcfs/forwarded_ioctls.h`).
- **A cache hit is the intended difference.** Answering without touching
  the backing, and so without spinning the disk up, is the whole point and
  the only divergence that needs no further reason.
- **Any other divergence is a recorded decision with its reason,** in this
  document, and has a question row for russ if it changes user-visible
  behavior or a guarantee.

A claim about what the backing, the kernel or POSIX promises cites its
source where it is written, and a native differential test backs it where
it can be measured (`docs/style.md` 1.12).

- **Recorded birth-time (btime) divergences.**
  - **Not served today.** A statx through dcfs omits `STATX_BTIME` even
    when the backing reports it: `dcfs/fuse_dispatch.cc` does not
    dispatch `FUSE_STATX`. This is deferred by R4 of the
    [btime design](/docs/plan/notes/btime-design-2026-11-02.md), not a
    permanent exception. It ends at plan step 25.40, "Support
    FUSE_STATX" (`docs/plan/phases/25-style-convergence.md`).
  - **Last reported value once served.** After 25.40, if the backing
    stops reporting btime for a live object, dcfs goes on serving the
    last btime it reported (the btime design's R2 and section 1), rather
    than clearing it. Keeping known identity evidence avoids losing it on
    an omission (`formal/ident.tla`: `KnownBtimeKept`). The kernel does
    the same for any FUSE inode: `fs/fuse/inode.c:284-287` (Linux v6.18,
    the nearest release readable on this machine to the pinned 6.18.68,
    `fuse_change_attributes_common`) sets `FUSE_I_BTIME` and stores btime
    only when `STATX_BTIME` is set; an omission clears neither. This is a
    continuing decision for that live object, not an exception that ends
    at 25.40; it ends with the object's lifetime.
