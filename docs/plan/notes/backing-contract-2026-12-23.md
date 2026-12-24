# What dcfs needs of a backing file system

2026-12-23, row F3062. Read from the source of dcfs at b990d751a and Linux
v7.3-rc7; nothing here was run on f2fs. The goal
(russ, 2026-12-23): dcfs works on any Linux file system that meets a
written contract; ext4, xfs and btrfs only do single steps better. The
choices that differ by type stand in `dcfs/backing_filesystem.h`; this
note is the list of what every type must give.

## What dcfs does today on f2fs

f2fs has a UUID (`super_set_uuid`, `fs/f2fs/super.c`) and file handles, so
the start accepts it. In order:

1. `GetDeviceId`: statfs, then `FS_IOC_GETFSUUID`. Works. The 16 bytes are
   the identity, `subvol_id` is 0.
2. `Probe`: `statx` of SOURCE, `f_namelen` (f2fs: 255), `ReadGeneration`
   (`FS_IOC_GETVERSION`; f2fs answers it, `fs/f2fs/file.c`). An inode
   number at or above 2^63 is refused with ENOTSUP (`RefuseReservedIno`).
   f2fs numbers are 32 bits, so this never fires.
3. `FileHandle::FromFd`: `name_to_handle_at`. f2fs has export operations.
4. `InitRoot`: reads the mount's flags (atime policy, read-only at start)
   and the kernel release, and whether syncfs fails on a stopped source:
   for f2fs, no (`SyncfsFailsOnStoppedSource` knows ext4 and xfs only).
5. Serving: every object by handle and `statx`. The birth time comes from
   `STATX_BTIME`; f2fs sets it only when the inode has the extra attribute
   (`fs/f2fs/file.c`:`f2fs_getattr`, Linux v7.3-rc7), else it is unknown,
   which dcfs handles (`KnownBtime`, `BtimesAgree`). The generation is read by
   ioctl and is 0 where the ioctl is missing (`ReadGeneration` takes ENOTTY,
   EOPNOTSUPP, ENOSYS, EACCES, EPERM as "unknown").
6. xattrs: `listxattr` and `getxattr` as root; a type that says nothing
   about `trusted.*` (`TrustedNamesListedBy`, default `kUnknown`) is asked
   as the caller each time. Correct, and one backing call more.
7. Sync point (until row F3061's `fsync` code): `syncfs`, then `fsync` of the
   root, because f2fs is not
   known to fail syncfs once stopped, which is right: a
   stopped f2fs answers syncfs with 0 (`f2fs_sync_fs` returns 0 on a
   checkpoint error) and fails every fsync (`f2fs_sync_file`: EIO).

So f2fs is served, and what is wrong is only what is unverified, below.

### Where dcfs would behave wrongly, or rests on the three

| Place | What it rests on | On f2fs | Verdict |
|---|---|---|---|
| `IsBoundary` | a directory with its own `st_dev` is a subvolume (the clone has no mounts below) | never one | generic |
| `IdentifyBoundary` | on btrfs, inode 2 is a placeholder | other types: asks `BTRFS_IOC_GET_SUBVOL_INFO`, ENOTTY if ever reached | unreachable off btrfs, still a btrfs ioctl on the generic path |
| `SubvolumeRootHandle` | btrfs handle layout, `BTRFS_FIRST_FREE_OBJECTID` | not reached | btrfs only |
| `TrustedNamesListedBy` | f_type lists | asked as the caller | generic, slower |
| `SyncfsMadeDurable` | read-only after an error is seen by `ST_RDONLY`; stop seen by fsync of root | f2fs sets `ST_RDONLY` with `errors=remount-ro` (`fs/f2fs/super.c`) and fails fsync | generic holds, untested |
| `ReadGeneration` | generation 0 means unknown | ok | generic |
| inode numbers | below 2^63 | ok | refuses at the first object at or above, not at the start |
| `statx` fields | `STATX_BASIC_STATS`, `STATX_BTIME` optional, `stx_blksize`, `stx_rdev` | ok | generic |
| `RENAME_*` | passes NOREPLACE, EXCHANGE, WHITEOUT; the filesystem answers EINVAL for one it lacks | f2fs has all three (`f2fs_rename2`) | generic |
| `O_TMPFILE` | `openat(".", O_TMPFILE)` on the directory | f2fs has it | the backing's own EOPNOTSUPP reaches the caller where it lacks it |
| directory `fsync` | `FsyncDir` passes through | f2fs ok | where a type has none (erofs: EINVAL), the caller sees it |
| `FS_IOC_*` | fileattr, `FS_IOC_GETVERSION`, FITRIM, label are forwarded | f2fs answers its own | generic |
| `f_namelen` | read once, longer names refused | 255 | generic |
| the start | needs only UUID and handles | accepted though untested | a type is accepted without any test (row F3062) |

What is not known on f2fs and has no test: that `name_to_handle_at` handles
survive a remount and a power loss (f2fs encodes inode number and
generation); that `open_by_handle_at` of a deleted file gives ESTALE and not
another object; that `syncfs` makes everything durable after a `rename` and
a `link` (the checkpoint does, by `f2fs_sync_fs(sync=1)`, read not run).

## The contract

One row for each thing dcfs needs. "Promised by" is the documented interface
(man page, or the kernel's Documentation), or the check at the start.

| # | dcfs needs | Promised by | Checked at the start | When missing |
|---|---|---|---|---|
| 1 | A stable identity of the file system, 16 bytes, the same across mounts and reboots | `FS_IOC_GETFSUUID` (`include/uapi/linux/fs.h`, Linux 6.9) | yes: `GetDeviceId` | refuses to start (Unimplemented, names the type) |
| 2 | A handle for every object that outlives a restart | `name_to_handle_at(2)`, `open_by_handle_at(2)` | yes: `FileHandle::FromFd` of SOURCE | refuses to start |
| 3 | A handle of a deleted object fails with ESTALE, never opens another | `open_by_handle_at(2)`, ESTALE | no | cache serves a wrong object. Open point 1 |
| 4 | Inode numbers unique in the file system, constant for an object's life, below 2^63 | `stat(2)`, `statx(2)` `stx_ino` | the root only; each object when read | ENOTSUP for that object |
| 5 | One `st_dev` for the whole tree, no mount below SOURCE's own | the clone of SOURCE (`CloneSource`) | by construction | a directory with another `st_dev` is a boundary stub (btrfs only has them) |
| 6 | `statx` of any object with the basic stats | `statx(2)` | root | start fails |
| 7 | Generation, birth time: optional | `FS_IOC_GETVERSION`, `STATX_BTIME` | no | unknown (0, none); an object is then told apart by handle bytes alone. Open point 2 |
| 8 | No change that nobody asked for (no background rewrite of names, times or sizes) | none: an assumption (russ, 2026-12-20, "out-of-band backing changes are assumed never to happen") | no | stale cache; NFS is excluded for this reason (row F1628) |
| 9 | `fsync(2)` of a file makes its data and attributes durable, of a directory the names in it (russ, 2026-12-23: "For syncing, I think we can still do fsync"; until that code lands, `syncfs`) | `fsync(2)` | no | an error keeps the row dirty: a re-read after a crash. A type that answers a directory's `fsync` with EINVAL (erofs) is read-only |
| 10 | A failure to write is reported by an `fsync` | `fsync(2)`, EIO | no | not seen: after a power loss the cache may name what the disk lost. The start warns for a type dcfs has no check of its own for |
| 11 | A name made durable brings its object, no older than its creation | none written; every file system that keeps names and inodes consistent after a crash does | no | a new object's row must wait for its own `fsync`, which a symlink cannot have (`formal/known_bugs/writeback_name_without_object`) |
| 12 | xattr calls answer as the file system does; a type without them answers ENOTSUP | `xattr(7)`, `listxattr(2)` | no | the cache records no xattrs |
| 13 | `trusted.*` names: who is listed them | none uniform | no | asked as the caller each time (slower) |
| 14 | `rename(2)` flags, `O_TMPFILE`, `copy_file_range`, `SEEK_DATA`: the file system's own answer | `renameat2(2)`, `open(2)`, ... | no | the error reaches the caller |
| 15 | `f_namelen` is the real limit | `statfs(2)` | read at the start | a longer name is refused by dcfs with ENAMETOOLONG |
| 16 | The source's mount flags (read-only, atime) read at the start | `fstatvfs(3)` | yes | none: read-only changes at remount are followed (step 11.5b) |

## What follows

1. Row 3 (handles of deleted objects, handles across a reboot) cannot be
   shown by a check at the start. It gets a test on a real f2fs (Main adds it
   to the guests).
2. Row 7: a type that gives neither a generation nor a birth time, and whose
   handles do not change when an inode number is reused, could make dcfs take
   a new file for an old one. The start refuses a type that answers neither.
   (What tells of the handle bytes is not known at the start.)
3. A type with no choices of its own is served the generic way, and the start
   logs a warning that says so, and that a failure the file system does not
   report cannot be seen.
4. No list of refused types: zfs fails row 1, and NFS (row 8) gets its own
   work (row F1628) and is refused by row 1 until then.
5. `GetSubvolumeInfo` and the btrfs handle layout leave the generic path when
   `backing.cc`'s choices move.
