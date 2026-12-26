# NFS as a backing: what of the 2026-10-17 design still holds

Written by: Opus 5.6 (2026-12-23), a worker for Product. Row F1628.

Status: a reading study. No code was changed and no guest was run. Read:
dcfs at `836e43e5b`, the design (`docs/design.md`, "Backings without a
filesystem UUID"), plan steps 14.10 and 14.10b, and Linux v6.18. Where
v6.12 or v7.3-rc7 differ in a way that matters, the text says so.

Marks: a claim with a citation was read there. **[I]** is inferred from
what was read, and not measured. **[M1]** to **[M12]** name the
measurements listed near the end. Kernel paths are v6.18 unless named.

## The answer in short

- The identity half of the design holds: `f_type` plus the root row's
  handle check. The clone of SOURCE works with it.
- The design has holes. They are not in identity. They are in what the NFS
  client does with names, permissions and errors.
- **Deleting a file is the largest hole, and the present protocol does not
  handle it.** dcfs itself makes the client rename the file to `.nfsXXXX`,
  because it takes an `O_PATH` descriptor before each unlink. The client
  then changes the directory a second time, later, with no request that
  dcfs sees. The cached attributes and the cached listing can both be wrong
  from then on, for ever. In another common case the opposite happens: the
  file is really removed while a program still has it open.
- **Access lists on the server can be bypassed.** With NFSv4 dcfs sees only
  the mode bits, and the kernel lets a caller in by them.
- **A `crossmnt` child breaks the listing of its parent**, and dcfs makes
  the kernel print a WARN.
- One ruling no longer stands on its reason: soft mounts (question 8).

So "only the identity check refuses NFS" is true, and removing that check
alone would be wrong.

## 1. Step 14.10b's code list against today's code

| Item | State | Why |
| --- | --- | --- |
| 1. `SourceIdentity` | still needed, smaller | `dcfs/device_id.cc:GetDeviceId` still returns `Unimplemented` on `ENOTTY`. |
| 1b. `FileHandle::FromDirEntry` | done another way | The mount-id branch is gone. It tags the handle with `GetDeviceId(dirfd)`. The clone has no mounts below it. |
| 1b. `MountFds` | still a map, one entry | Only `dcfs/backing.cc:InitRoot` and `Startup` insert, both the source. The map should go. |
| 1b. `filesystems`, `PurgeFilesystem` | table exists, only the source row is written | `AddFilesystem` has no caller outside tests (comment in `backing.cc:StartupPurge`). |
| 1b. automounted child | **changed: the design's test does not work** | See below and question 2. |
| 2. start compares identities | exists | `main.cc:RunDaemon`, `backing.cc:InitRoot`, `CheckRootMatchesCache`. Only the message for NFS is missing. |
| 3. `EOVERFLOW` of SOURCE's handle | still needed | Today the bare errno comes from `CheckRootMatchesCache`. |
| 4. the parent check | **unsound when this was written; done** (step 3) | `backing.cc:StaleOrUnreadable`: `if (err == ESTALE \|\| err == ENOENT) continue;`. `VerifyBackingIdentity` still returns its `statx` error unconfirmed. |

Item 1's open question, whether to keep a device per handle: **drop it**.
There is one filesystem per database, by design and now by construction
(the clone). Remove the device from `FileHandle`, `inodes` and `MountFds`,
and delete `filesystems`, `AddFilesystem`, `PurgeFilesystem` and
`StartupPurge`. `docs/design.md` ("Boundary stubs") already names the last
three as waiting for deletion. Two readers need a new home for the source's
`f_type`: `dir_cache_fs.cc:TrustedNamesListedToCaller` and `migrate.cc`.
The schema may change without a migration (not shipped).

Every other use of `DeviceId`: `MountFds::Get` in `OpenRoot`,
`StatFilesystem`, `FindSubvolumeNow` and `FileHandle::Open`; equality in
`InitRoot`, `main.cc`, `ParentOf` (is this the root?), `RecordChild` (same
object?) and the unique key of `inodes`; the hash key of the removed-object
holders in `context.h`. All mean "the source" today. None can meet a second
filesystem, except by an automounted child, which question 2 stops earlier.

Item 4 needs the second of its two fixes: send the identity `statx`'s
`ESTALE` through `StaleOrUnreadable`, so that `OpenNode` never returns an
unconfirmed `ESTALE`. Then the `continue` is right as it stands. The first
fix (look whether the parent's row is gone) leaves every other caller of
`OpenNode` with an unconfirmed `ESTALE`, which `BackingNlink` also takes as
"gone".

## 2. The clone, a `crossmnt` child, and a referral

**The clone works on an NFS mount [M1].** `open_tree` clones a mount and
asks the filesystem nothing (`fs/namespace.c:get_detached_copy`). A SOURCE
that is itself an automounted child is fine: the open of SOURCE mounts it,
and the new namespace gets a copy of it. `STATX_MNT_ID_UNIQUE` is the
mount's own. An automounted SOURCE expires when idle between two runs
(`fs/nfs/namespace.c:nfs_expire_automounts`), so the next start sees another
mount and recovers its dirty rows instead of carrying them. That is right,
and costs reads.

**No automount can happen inside the clone.** Closing the `O_PATH`
descriptor in `clone_source.cc:CloneInNewNamespace` dissolves the clone's
namespace (`fs/namespace.c:dissolve_on_fput`). A mount onto it then fails
with `EINVAL` (`do_add_mount`: `if (!parent->mnt_ns) return -EINVAL`).

**What stands there instead.** The client makes a directory inode with its
own operations, `i_fop = NULL` and `S_AUTOMOUNT` (`fs/nfs/inode.c:nfs_fhget`).
The same for a referral. What dcfs does with it, step by step:

| dcfs step | Result |
| --- | --- |
| `openat(O_PATH \| O_NOFOLLOW)` | No automount: `fs/namei.c:follow_automount` returns `-EISDIR` when no open or directory flag is set. |
| `statx` | `st_dev` of the parent. The inode number is `mounted_on_fileid`. `STATX_ATTR_AUTOMOUNT` is set (`fs/stat.c:vfs_getattr_nosec`). |
| `IsBoundary` | **false**: it compares `st_dev` only. |
| `FileHandle::FromFd` | A handle, with the child filesystem's server handle in it. |
| `ReadGeneration`: reopen `O_RDONLY` | **`WARN_ON(!f->f_op)` and `ENODEV`** (`fs/open.c:do_dentry_open`). |
| `PopulateDirectory` | Returns the error: the parent cannot be listed **[I]**. (M2 measured the attribute: in a clone the child has `STATX_ATTR_AUTOMOUNT` and the parent's `st_dev`; the reopen was not run, as it makes the kernel WARN.) |

With `panic_on_warn` the machine stops. So the old item 1b, "the mount-id
change itself must decide", would never fire: nothing changes.

Fix: a child whose `statx` has `STATX_ATTR_AUTOMOUNT` is a boundary. Serve
it as a stub, as a subvolume is. "One instance per filesystem" settles this,
with the administrator binding the child over the stub. The stub needs an
identity without btrfs. `dcfs/subvolume.h:Placeholder` has that already: a
nodeid from a counter, and a random generation.

## 3. Start checks and per-operation differences

**The start.** Nothing but the identity check refuses NFS.

| Check | On NFS |
| --- | --- |
| `CloneSource`, `SourceMountId` | Work **[M1]**: a clone of the mount, and of an automounted child, has a mount id of its own, and a handle opens on each. |
| `RefuseIfForcedReadOnly` | Compares `ro` in mountinfo. No false refusal found. An export that is read-only on the server is not seen: writes get `EROFS`, as natively. |
| `BackingStackDepth` | 0. |
| `SuperblockProbe` (quotactl) | Asks about dcfs's own superblock, not the backing. |
| `WarnIfOutsideCrashContract` | About the cache database's disk, not SOURCE. |
| `Probe` (`f_namelen`) | The server's limit (`fs/nfs/super.c:nfs_statfs`). |
| `RefuseReservedIno` | A server that hands out numbers from 2^63 up cannot be served. Unlikely, and refused loudly. |
| `SyncIfOwed`, `SyncfsMadeDurable` | Pass. The root's fsync is a no-op (question 7). |

**The version of the protocol.** Three facts:

- NFSv4.1 and 4.2 open by handle (`NFS4_OPEN_CLAIM_FH`,
  `fs/nfs/nfs4proc.c:_nfs4_do_open`).
- NFSv4.0 cannot, and **cannot even make a handle**: `name_to_handle_at`
  gives `EOPNOTSUPP` **[M3]**, because `fs/nfs/super.c:nfs_initialise_sb` sets
  the export operations of NFSv4 only with `NFS_CAP_ATOMIC_OPEN_V1`, which
  minor version 0 lacks. (The first reading, `nfs4_map_atomic_open_claim`,
  was about an open that never comes.) 4.1, 4.2 and 3 open by handle, with
  `O_RDONLY` and `O_RDWR`, with a cold dentry cache **[M3]**.
- NFSv3 has no open and no birth time **[M3]**. Its client has POSIX ACLs only
  through the NFSACL side protocol, which the guest's knfsd does not serve:
  `system.posix_acl_access` is `ENODATA`, and a member of the group the list
  refuses is refused there too **[M5]**.

The existing test proves only `O_PATH` opens by handle (`tools/testutil.c`,
`handle-stat`), and only with NFSv4.2.

**Operations.** "As the backing" means that dcfs passes the backing's answer
on, and needs nothing.

| Operation | The backing (NFSv4.2) | dcfs now | Verdict |
| --- | --- | --- | --- |
| `FS_IOC_GETVERSION` | `ENOTTY` | 0 = unknown, but it first opens each file: an `OPEN` per file listed (with a delegation held, an `ACCESS` and no `OPEN`; a `CLOSE` each on 6.12 only) **[M11]** | right, and wasteful: skip it on NFS |
| `FS_IOC_GETFLAGS`, `FITRIM`, labels | `ENOTTY`; v7.3-rc7 has `nfs_fileattr_get` | passes on | as the backing |
| `user.*` | works if the server has RFC 8276 | caches | right |
| `trusted.*`, `security.capability` | `EOPNOTSUPP` to set | passes on | as the backing |
| `system.posix_acl_*` | none on NFSv4 (`EOPNOTSUPP` **[M5]**; `ENODATA` on NFSv3 without NFSACL) | `ENODATA` | see "Permission" |
| `system.nfs4_acl` | listed if the server has ACLs | read for every object, cached, **not forgotten by a chmod** | **wrong**, see below |
| `RENAME_NOREPLACE`, `EXCHANGE`, `WHITEOUT` | `EINVAL` (`fs/nfs/dir.c:nfs_rename`) | passes on | as the backing |
| `O_TMPFILE` | `EOPNOTSUPP` | passes on | as the backing |
| `O_NOATIME` | no effect: the client never stamps (`S_NOATIME`) | passes on | see "Access times" |
| `copy_file_range`, clone | `COPY`, `CLONE`, else a local copy | passes on | as the backing |
| `fallocate` | mode 0, punch hole, zero range (`nfs42_fallocate`) | passes on | as the backing |
| `SEEK_HOLE`, `SEEK_DATA` | `SEEK`, else the generic answer | passes on | as the backing |
| locks | sent to the server | local to the kernel's FUSE | equal under exclusive access |
| leases | need a delegation (`nfs4_add_lease`) | `NoOpenFileLeft` then says "not known" | safe: files stay held at a stop |
| `name_to_handle_at` | type is the length in words | no flags used | right |
| `statfs` | an RPC each time | passes on | as the backing |
| `close(2)` of a written file | writes back, and **returns write errors** | `Flush` replies 0 and touches nothing | **wrong**, see below |
| `O_DIRECT \| O_APPEND` | `EINVAL` | `EIO` from the passthrough open (`fs/fuse/iomode.c`) **[I]** | small |

**`system.nfs4_acl` goes stale.** The server derives it from the mode when
there is no ACL (`fs/nfsd/nfs4acl.c:nfsd4_get_nfs4_acl`). So a chmod changes
it. `dir_cache_fs.cc:XattrsChangedBySetattr` knows only
`system.posix_acl_access`. Do not cache `system.nfs4_*` at all.

**Errors at `close`.** NFS reports `ENOSPC` and `EDQUOT` of a background
write at `fsync` or `close` (`fs/nfs/nfs4file.c:nfs4_file_flush`). Over dcfs
a passthrough write leaves its error on the backing file, and no one flushes
it: the kernel only sends `FUSE_FLUSH`, and `DirCacheFS::Flush` replies 0. A
program that checks `close` loses data without a word. `Flush` must flush the
backing: a `dup` and a `close` of the shared writable descriptor runs the
client's flush and returns its error (`fs/open.c:filp_flush`) **[M4]**: the
`close` of the `dup` gets `ENOSPC`, then the original's gets 0.
ext4, xfs and btrfs have no such flush, so nothing changes there.

**Permission.** This is a security matter, and the old design does not
mention it.

- dcfs mounts with `default_permissions`: the kernel decides by the mode and
  the POSIX ACL that dcfs reports.
- Natively the server decides: `fs/nfs/dir.c:nfs_permission` sends `ACCESS`
  as the caller, or leaves it to the `OPEN`.
- With an ACL on the server, the group bits of the mode are the ACL's mask,
  not the group's rights. knfsd sends the mode as it is
  (`fs/nfsd/nfs4xdr.c:nfsd4_encode_fattr4_mode`). NFSv4 has no POSIX ACL to
  show, so dcfs reports none.
- Example: mode 0600, then `setfacl -m u:bob:r`. The mode reads 0640 and the
  group's own entry is `---`. Natively a member of the group is refused.
  Over dcfs the kernel sees 0640 and no ACL and lets the member in. The
  passthrough file was opened by dcfs as root, so the read works
  **[M5]**. bob, who may read, is refused.
- An export that maps callers (`all_squash`, `root_squash`) has the same
  shape: the server decides for another user than the kernel does.

**Access times.** The client marks each inode `S_NOATIME`
(`fs/nfs/inode.c:nfs_fhget`): only the server stamps, by its own mount's
rule, and only when a request reaches it. `InitRoot` takes `relatime` from
the NFS mount's flags, and `StampAtime` then predicts access times of
directories and symlinks. On NFS the prediction has no basis: use
`AtimePolicy::kNever`. A listing served from the client's own cache does not
move the time natively either.

## 4. Deleting a file that is open: `.nfsXXXX`

**When the client renames.** `fs/nfs/dir.c:nfs_unlink` renames the file to
`.nfs<fileid><counter>` if the *name's dentry* has another user
(`d_count > 1`). Any descriptor on that dentry counts, `O_PATH` too.
`nfs_rename` does the same to a file it replaces. The real `REMOVE` is sent
when the last user of the dentry goes (`nfs_dentry_iput`,
`nfs_complete_unlink`), and it is asynchronous. No kernel of the three
escapes this: the client knows an NFSv4 flag with which a server keeps open
files (`NFS_INO_PRESERVE_UNLINKED`), and knfsd never sends it.

**dcfs triggers it itself, on an ordinary `rm`.**
`DirCacheFS::HoldForRemoval` opens the object `O_PATH` just before
`unlinkat`, whenever the kernel counts a lookup of it. An unlink has always
just looked it up. The written-file hold (`HoldUntilForget`) and every open
file count as well.

**Unless the descriptor is on another dentry.** dcfs opens by handle.
`fs/nfs/export.c:nfs_fh_to_dentry` ends in `d_obtain_alias`, which takes any
dentry the inode has, or makes a nameless one. If the client's dentry cache
was cold (a warm start, or memory pressure), the descriptor pins a nameless
dentry. The unlink then finds the name with one user and **really removes the
file, although it is open** (`d_splice_alias` merges directories only).

So there are two cases, and dcfs cannot tell which it got.

*Case A: renamed.*

1. Phase 3 reads the parent: right at that moment.
2. It reads the child through the held descriptor. The link count is still
   1, so `ReadRemoval` keeps the row of an object that no name leads to.
3. The held descriptor closes. The client sends `REMOVE`. The parent's
   mtime, ctime and change counter move. dcfs has recorded the old ones as
   current. **Wrong from here on**, until something opens the directory by
   handle and `ReconcileAttrs` reports an "out-of-band change" that dcfs
   made itself.
4. If a program holds the file open, the same happens at its last close.

The listing: the unlink leaves it complete, without the `.nfs` name. A
native `ls` shows that name while it exists. The harmful order is the other
one: a directory listed while a `.nfs` name is in it. `PopulateDirectory`
records the name as present and the listing as complete. The file then goes
and dcfs never hears of it: **a name that does not exist is served for
ever**, and its stat fails. A daemon that dies and restarts at once can list
its predecessor's `.nfs` names in the same way.

*Case B: removed.* The descriptor's inode is gone on the server. Phase 3's
`statx` gets `ESTALE` **[M6]**: an ERROR line for each `rm`, and a row
never retired (`ReadRemoval` returns early). Worse, a program that still has
the file open has lost what NFS gives it natively. knfsd with NFSv4 may keep
serving it until the server restarts **[M6]**; after the restart `ESTALE`.
NFSv4.1 is the same as 4.2. With NFSv3 the next read, and the `statx`, are
`ESTALE` at once for a file opened by handle; a file opened by name is renamed
on NFSv3 too **[M6]**.

**`rmdir`.** The server holds `.nfs` files, so `rmdir` is `ENOTEMPTY` until
the last user is gone. Natively too, and there `ls` shows why. For
`rm -r` of files that no program has open, dcfs must have closed its hold
before it serves the `rmdir`. The hold ends at `FORGET`. The kernel queues
that before `unlink` returns, and `fs/fuse/dev.c:fuse_dev_do_read` serves
forgets first, but only up to a batch: after 16 it lets up to 8 requests
through. With a long queue of forgets an `rmdir` can pass its own `FORGET`
and get a false `ENOTEMPTY` **[I, M7]**. The client itself is safe: `rmdir`
waits for a `REMOVE` under way (`rmdir_sem`).

**Plainly: the present protocol does not handle this.** It assumes that a
directory changes only by a request dcfs serves. Here dcfs, or a program's
close, changes it with no request at all.

**What to build** (rewritten the same day, after the model:
`formal/nfs_removal.tla`, and `formal/README.md`, "The NFS removal model").
The rules that stood here had dcfs hold the file by its name and look the
`.nfs` name up after its close. Two things were wrong with them. The lookup
does not wait for the `REMOVE` (M8, measured on v6.18). And dcfs's own hold
makes every rename over a file two requests (`nfs_rename` renames the busy
old file first), so that a power loss between them leaves the name missing,
though no program held the file. The rules are now:

1. *Open by name.* dcfs opens a backing file by one of the names it knows,
   and compares the handle with the row's; on a mismatch it resolves the name
   again, as today. If it knows no name (a handle that came through an NFS
   export of dcfs, or names left unknown by a failure), it opens by handle,
   and then a later unlink removes the file under that open.
2. *Close before the change.* Before an unlink of a file or a rename over
   it, dcfs closes each descriptor that serves no open (the hold until
   `FORGET`; `HoldForRemoval` takes none). The one that serves the opens
   stays, with its backing id, until the last `RELEASE` is served. Without
   passthrough it is all the program has. With passthrough the program's own
   file would keep the file, but closing the id breaks later opens: the
   inode keeps the old backing until its last close, and an open with
   another one fails with `EIO` (`fs/fuse/iomode.c`:
   `fuse_inode_uncached_io_start`, `fuse_file_io_open`).
3. *Mark, and prove.* Phase 1 marks the parent durably as one that may hold a
   `.nfs` name; the mark covers the file's attributes. It ends when the
   client's count of silly renames did not move over the syscall and there
   was no mark before, or when a later listing shows no
   `.nfs` name. Until then nothing of the two is recorded, and the kernel
   gets a timeout of 0. No open that dcfs knows of is no proof: a mapping
   outlives its `RELEASE` under passthrough.

An `rm` of a file nobody uses is then one request. `.nfs` names are shown in
listings, as NFS shows them. A stop and a start do nothing.

**What proves that no `.nfs` name was made** (rule 3; it first read "phase
3's read by handle finds the file gone"). `ESTALE` proves nothing: B4
measured it for a file that is there (`subtree_check`, a move, a server that
dropped the dentry), and the server answers it for an inode it cannot read
too (`fs/nfsd/nfsfh.c:nfsd_set_fh_dentry` maps every error but two to it).
The ways to know, for an `rm` that nobody else holds:

| Evidence | Requests more | Sound? |
| --- | --- | --- |
| The client's `sillyrenames` count, in the mountstats of the namespace dcfs holds alone | 0 | yes: `fs/nfs/unlink.c:nfs_sillyrename` raises it first of all, for unlink and rename, and nothing else makes a `.nfs` name |
| `ESTALE`, after the handle worked earlier in the request | 1 or 2 | no: the server may forget in between |
| A link count that dropped, both read from the server | 2 | yes, but only for a file with another link; the last link's inode answers `ESTALE` |
| A descriptor by name, held over the syscall, and its `/proc/self/fd` | 1 or more | it makes the `.nfs` name itself, and a rename two requests |
| A lookup of the `.nfs` name | 1 | the name ends in a counter of the client's that nobody shows |
| No open of the file since dcfs met it | 0 | no: a dead mount's holders, and a read or write under way keeps the dentry after the close |
| inotify's `IN_DELETE_SELF` before the parent's `IN_DELETE` | 0 | for the last link and `unlink` only; a rename does not tell |
| A listing | 1 or more | yes, and it reads the whole directory |

**Chosen: the count, and a listing when the count moved or cannot be read.**
It costs an `rm` no request. The parent's `GETATTR` stays. The rest is local:
one read of
the mountstats file of the namespace that dcfs holds alone (below) for each
removal, as the count that the last removal read is the one before this one.
It costs the clone's block only: one NFS block, about 0.2 ms, and nothing
for the user's other mounts.

**It does not prove the file gone, and the file's row needs no such proof.**
An NFSv4.1 server may promise, in the reply to an `OPEN`, to keep an open file
whose name is removed (`NFS4_OPEN_RESULT_PRESERVE_UNLINKED`;
`fs/nfs/nfs4proc.c:_nfs4_open_and_get_state` then sets
`NFS_INO_PRESERVE_UNLINKED`). `nfs_unlink` then removes the name of a held
file as well, and the count stands still; `nfs_rename` does not ask, and
makes its `.nfs` name. knfsd never makes the promise (no use of the flag in
`fs/nfsd` of v6.12, v6.18 or v7.3-rc7), but another server may. So the row
goes by who may still ask dcfs for it:

| Holder of a file with no name | Needs the row? |
| --- | --- |
| An open that dcfs has (`BackingFile`) | yes: `GETATTR`, `SETATTR`, `FSYNC` by nodeid. The row stays, unknown, until the last `RELEASE`, as today. |
| A mapping past its `RELEASE` | no: it reads and writes the backing file in the kernel, and sends dcfs nothing but the `FORGET` |
| A program of a dead mount | no: its requests fail in the kernel, its passthrough I/O asks nobody. `dead_held` and the `held_inodes` row stand for stores that would make cached attributes wrong, and no name shows these. Their end finds no row and goes on (`LateClose`, `NotFound`). |
| An `O_PATH` descriptor on dcfs's mount | an `fstat` is answered by the removed record. Today that record is made only with a descriptor held (`RetiredInMemory`); here it must be made without one and answer from the row it copied. |

On ext4 the code already deletes the row so: `ReadRemoval` retires a file
with a link count of 0 that dcfs has not open, whoever else pins its inode.

**The rule for the row**, no request in it: phase 3 deletes it if the count
did not move, the row knew a link count of 1, and dcfs has no open of the
file. With other links it reads the attributes by the handle, as today; an
`ESTALE` leaves them unknown. In every other case the row stays, unknown.
Keeping one is harmless and costs its space. It goes with the listing that
ends the mark, if the file has no other name and no open; so the mark must
say which files it covers. The start's sweep takes only a row whose link
count says 0 (`ForgetUnnamedRows`), so it does not find these.

For the code:

- The count is the 22nd number of the line `events:`, in the block that
  starts `device ... mounted on PATH with fstype nfs4 statvers=1.1`
  (`include/linux/nfs_iostat.h`: "User-space visible declarations"; the same
  in v6.12, v6.18 and v7.3-rc7).
  Refuse the count for another `statvers`.
- **Where the count is read: a mount namespace that dcfs holds alone.** The
  working clone of SOURCE is in no namespace, so it has no block, and the
  mount it was cloned from belongs to the user: read by its path, the block is
  another mount's the moment the user unmounts it and mounts the export again
  (`nosharecache` gives another superblock): a held removal through the
  clone then makes a `.nfs` name and the count read at PATH says +0
  **[M, `TheBlockFoundByPathIsAnotherMountsWhereAnotherStands`]**. A mount
  stacked over the original is found right only because the original is
  listed first. So at the start, after the working clone is made and its own
  descriptor closed (dissolved, as `CloneSource` makes it: a clone that is
  in a real namespace follows an automount point, and the walk into a
  `crossmnt` child that step 4 rests on, `EINVAL` today, would mount), dcfs
  makes a **second clone** of the same mount, for its block alone: the same
  superblock, so the same counters. A short-lived process (a fork of dcfs):
  1. `unshare(CLONE_NEWNS)` and makes every mount private;
  2. mounts a tmpfs on a directory of its own, makes a directory in it and
     `move_mount`s the second clone there (`MOVE_MOUNT_F_EMPTY_PATH`);
  3. detaches the **topmost** mount points only (`MNT_DETACH`, from
     `/proc/self/mountinfo`, the escapes of a mount point decoded: `\040`
     is a space): those below no other point on the list, once for each
     mount at exactly that point, so that a stacked mount goes with its
     second call. `MNT_DETACH` takes the subtree with it (`umount_tree`).
     Not the root, nor the mounts that the tmpfs's directory lies in.
     `unshare` copied all of the user's mounts, and the chroot alone would
     hide them and keep them: a disk or another export that the user
     unmounts later would stay busy for as long as dcfs lives. A walk of
     every point, children first, would fail or hang on an ordinary system:
     a mount point with a space, a mount hidden under another that was
     mounted after it, a mount below an NFS mount whose server is dead (the
     walk waits for it), an automounted child that expires in between.
     Nothing is read or waited on below a point this way. (Not a
     `pivot_root`: it refuses the initramfs root of the guest, and the test
     cannot use it.) **[M: a disk mounted before the namespace and unmounted
     after opens `O_EXCL`, and EBUSY without the detach; a stacked, a
     nested, a hidden mount and one with a space in its name, and 99
     binds, all before, leave 2 devices listed and nothing of the user's
     in the namespace]**;
  4. `chroot`s to the tmpfs and tells dcfs its pid on a socket. A process that
     ends without a word ends dcfs's wait too (the socket closes).

  dcfs then opens `/proc/PID/mountstats` once, from outside, and the
  process may end. The file lists the mounts of the namespace that lie below
  the root the file was opened with (`fs/proc_namespace.c:show_vfsstat`
  skips the rest), so it lists two devices, the tmpfs and the clone, however
  many mounts the user has; and the open file keeps the namespace and the
  root (`mounts_open_common` takes both), so it outlives the user's unmount
  of the original and the process itself. It is a file of a process, not a
  thread (`tid_base_stuff` in `fs/proc/base.c` has no `mountstats`), and a
  `pread` from offset 0 on the one descriptor gives the counters of that
  moment each time. The block there counted every held removal through the
  working clone: +1 in the first read, +1 after the user's unmount and
  another `nosharecache` mount at the path, +1 after the holder had ended,
  and the user's block of the original counts the same removals (one
  superblock)
  **[M, `TheSillyRenameCountInANamespaceThatHoldsTheCloneAlone`; 6.12, 6.18
  and 7.3]**. Take the clone's mount point in that namespace as the key, not
  a path of the user's.
- **The tmpfs root must stay beside the clone.** In a namespace with exactly
  one mount, the mountstats file never ends on 6.12 and 6.18 (`m_next` leaves
  the position, `m_start` finds the same mount again; mended in 7.3: Main's
  reading of `fs/namespace.c`, not run). Two mounts do not meet it, and the
  tmpfs is what the process has as a root anyway.
- **If making it fails**, dcfs on NFS does not start, and says which of the
  calls failed: `unshare`, `mount`, `move_mount`, `umount2` (it may fail:
  a mount that went meanwhile) or `chroot`. The other way, a mark that stays
  until a listing shows no `.nfs` name, needs a listing after each removal
  when the count cannot be read: a second path to test, for an environment
  that dcfs does not run in anyway (it requires full root). Once dcfs runs,
  a read of the count that fails counts as "moved": the mark and the
  listing, as the chosen rule says.
- **Where the tmpfs's directory goes decides what stays held**: the mounts
  that it lies in stay in the namespace, with their superblocks. So it is
  under `/run`, or directly on `/`; never under `/var` or on a data disk.
- A count that moved for another reason only keeps a mark. Nothing else makes
  it miss a silly rename: dcfs removes one name at a time.

**Measured for the count** (`kernel_facts_nfs_test`; 6.12, 6.18 and 7.3,
NFSv4.2, 4.1 and 3, except where said): it is the 22nd of 27 numbers of
`events:` in a `statvers=1.1` block. A plain unlink and a plain rename over a
file nobody holds leave it alone and make no `.nfs` name. Held (an `O_PATH`
descriptor, an open one, a mapping, or an `open_by_handle_at` on a client
that has the name's dentry), each raises it by exactly 1 and makes a `.nfs`
name; an open by handle on a client with nothing cached is a nameless dentry
and the file is removed: +0. NFSv4.2 only: a hard link held by its other name
is removed plainly (one `REMOVE`, no `RENAME`, the file lives); a held rename
across directories makes its `.nfs` name in the target's directory; a held
symlink is renamed like a file (+1); a directory is never renamed away (+0,
`rmdir` and rename over a held directory, whose descriptor is then `ESTALE`).
The count read on the other CPU than the unlink's is the unlink's at once
(`kernel_facts_nfs_cpus_test`, two CPUs). knfsd never sets
`NFS4_OPEN_RESULT_PRESERVE_UNLINKED`, so the skip of the silly rename in
`nfs_unlink` never applied in these runs.

**A rename that fails may already have made the `.nfs` name** (item 4;
`ARenameThatFailsAtTheServerStillSillyRenamedTheTarget`). `nfs_rename`
silly-renames a held target first and sends its own `RENAME` after. With
the source immutable on the server and the target held: the syscall fails
with `EPERM`, the count is +1, the target's name is gone and a `.nfs` name
stands in its place, and the held file reads. So the count is read after a
failed removal too, and a failure is not "nothing changed". **Requirements:
`formal/nfs_removal.tla` gets a syscall that fails after the target is
renamed, before step 7; and step 7 reads the count after a failure, and
keeps the mark if it moved.**

**Where else dcfs takes `ESTALE` for "gone"** (read, not run, at
`cee3d26ff`; the rows that step 3 changed say so):

| Place | On NFS |
| --- | --- |
| `backing.cc:ReadRemovedAttrs`, `dir_cache_fs.cc:ReadRemoval` | **unsafe**: `ESTALE` and a known last link retire the row, and no name is asked. The rule for the row above decides instead. |
| `backing.cc:VerifyBackingIdentity` | was unsafe, done in step 3 (`Reach`, `OpenNode`): its `statx` returned `ESTALE` unconfirmed. On NFS this is the usual place: an open by handle that finds the inode in the client's cache asks the server nothing (`fs/nfs/export.c:nfs_fh_to_dentry`), so the first word from the server is the `statx`'s. |
| `backing.cc:LateClose` | was unsafe, done in step 3: `ESTALE` ended the hold with the row still there. It now asks whether the row is there. |
| `backing.cc:ForgetIfGone` (was `StaleOrUnreadable`) | asks the present name; with none it keeps the row (step 3; before, it took the object for gone). A name that now gives another handle counts as another object, so a live file moved under `subtree_check` loses its row and its nodeid, perhaps while a program has it open. **Step 3 leaves that as it is**: row F3075, one cause with `FindMatchingRows`. |
| `ForgetIfGone`'s directories above | done in step 3: a directory's `ESTALE` is asked about like the object's own, each once, in a loop; a directory's handle never holds its parent (`exportfs_encode_fh`), so a move does not make it stale |
| `metadata_cache.cc:FindMatchingRows` | not `ESTALE`, the same cause: a known inode number with another handle deletes the old row. Under `subtree_check` two links of one file in two directories would take the row from each other at each lookup (row F3075). |
| `backing.cc:BackingNlink` (the start's probe) | the one place that takes an object with no name for gone, after asking the unknown names (`ForgetRecoveredIfGone`) |
| `PinGone`, `CheckPinLive`, the stubs in `Readdirplus` | btrfs only |

The rows about moved files are why README should ask for `no_subtree_check`,
the default of `exportfs`: not for rule 3, which needs nothing of the export,
but because identity by handle does not survive a move without it.

**Compared, and not chosen: dcfs renames the file into a hidden directory of
its own**, and unlinks it there at the last `FORGET`; a file that is replaced
is linked there first. The model kept every property with it, for `O_PATH`
users too (3.4 million states). Against it:

| | Close before | Hidden directory |
| --- | --- | --- |
| Requests for an `rm`, a rename over a file | 1, 1 | 2, 3 (`LINK`, `RENAME`, `REMOVE`) |
| Left behind by a crash of dcfs | nothing | the file, until the next start, or for ever if there is none |
| In the user's export | nothing | a directory in SOURCE's root, seen by all but dcfs; writable by every caller, or the rename runs as root and the server's own check is skipped |
| `subtree_check` | no handle changes | the handle holds the parent (`fs/nfsd/nfsfh.c:_fh_update`), so old handles can go stale at each `rm` |
| Link counts | the backing's | one too many on a file's other names; a server without links, or at its limit, needs another way |
| Several subvolumes or project directories in an export | no matter | the rename fails with `EXDEV`, and the first scheme is needed as well |
| New rules | three | four, one of them at the start |

**What the choice gives up.** A program that holds a file by an `O_PATH`
descriptor on dcfs's mount cannot open it by that descriptor after the
removal: `ESTALE`, where NFS alone keeps the file. dcfs is not told of such a
descriptor, and the count of lookups does not tell it either: the kernel has
just looked the name up at every unlink. An open by path that races the
removal is safe: the VFS looks the path up again on `ESTALE`
(`fs/namei.c:do_filp_open`).

Two smaller ones, when a request is served before the `RELEASE` of an earlier
close: a false `ENOTEMPTY`, and a rename that is two requests. The kernel
sends `RELEASE`s in order while fewer than `max_background` background
requests wait for their reply (`fs/fuse/dev.c:flush_bg_queue`). dcfs cannot
tell a `RELEASE` that the kernel holds back from a program that has the file
open except by emptying the queue, which other programs can keep from ever
being empty; so this stays a limitation.

`max_background`: dcfs asks for none (`dcfs/fuse_wire.h:InitLimits`), so the
kernel uses 12. It may ask for up to 65535, a 16-bit field; the limit
`max_user_bgreq` binds only a server without `CAP_SYS_ADMIN`
(`fs/fuse/inode.c:process_init_limits`). A higher one lets more `READ`s of a
file without passthrough wait in front of other requests, and dcfs serves one
at a time. Readahead stops at `congestion_threshold`, a number of its own (9
by default). With passthrough no such `READ`s come. So: raise it only when
passthrough is granted. It makes the two cases above rarer and proves
nothing. [I]

**Measured since, for the removal scheme** (`kernel_facts_nfs_test`, 6.18 on
4.2 unless said):

- *A rename over a file that is held* (an `O_PATH` hold, an open one or a
  mapping of the name's dentry) is two `RENAME`s and no `REMOVE`, with a
  `.nfs` name in between, and the held file reads on **[M, B3]**. Held through
  a nameless dentry only, it is one `RENAME`, no `.nfs` name, and the
  descriptor gets `ESTALE`. A rename of a `.nfs` name to another directory is
  refused with `EBUSY` by the VFS (`fs/namei.c:may_delete`).
- *Nobody holds the name*: an unlink is one `REMOVE`, a rename over it one
  `RENAME`, no `.nfs` name; a dentry that an open by handle made and closed
  does not count as a holder.
- *A held file renamed into another directory* is one `RENAME`; the handle the
  client has stays the same bytes **[M, B4]**. **Requirement for steps 3
  and 7:** with `subtree_check` on the export, an old handle of a file moved to
  another directory is `ESTALE` on a server that has dropped the file's
  dentry (a restart, or the disk mounted again), because the handle names the
  old parent (`fs/exportfs/expfs.c:exportfs_decode_fh_raw`); a file renamed
  inside one directory is not stale, and without `subtree_check` nothing is.
  So an `ESTALE` of a handle is not proof that the file is gone: dcfs
  resolves the row's name again before it takes the file for gone. A client
  that looks the moved file up again gets another handle.
- *Close errors through passthrough* **[M, B7]**: on a full server a write
  past the allocated block, a `dup` and the `close` of it: natively `ENOSPC`
  at the `close` and at the `fsync` after it, with a write delegation or not.
  A `FLUSH` that does a `dup` and `close` of the server's own descriptor
  of the backing file gives the same (on 6.18, where the write itself
  returned OK). One answered 0 (dcfs now) loses the
  error at the `close`; the server's `FSYNC` as an `fsync(2)` of that
  descriptor still reports it. On 6.12 which of the write, the `close` and
  the `fsync` gets the error varies with writeback; none loses it.
- *7.3*: the last close of a renamed file whose client holds a write
  delegation sends a `DELEGRETURN` first, and in 7.3 it carries a `SETATTR`:
  the `close(2)` then waits for the server's disk, where in 6.18 it did not.
- *Passthrough holds the file*: after the server has closed its descriptor and
  its backing id, a program's passthrough file keeps the NFS file's dentry:
  an unlink makes a `.nfs` name, which goes at `close(2)`, or at the `munmap`
  of a mapping whose descriptor is closed; a write after the unlink keeps it
  until writeback.

## 5. The client's own caches

**After dcfs's own change, `statx` and a listing are current** for each
change that the client makes itself. dcfs asks for ctime and mtime in every
`statx` (`kAttrMask`), and that decides:

| Change | What the client does |
| --- | --- |
| create, mkdir, link, unlink, rename (NFSv4) | `nfs4_update_changeattr` marks the directory's ctime, mtime and data invalid, so the next `nfs_getattr` asks the server and the next `nfs_readdir` rereads (`nfs_revalidate_mapping`). |
| the moved or removed file | `NFS_INO_INVALID_CTIME` and `_CHANGE` (`nfs_rename`, `nfs_drop_nlink`). |
| setattr | takes the server's answer, and marks invalid what it lacks (`nfs_setattr_update_inode`). |
| `user.*` xattrs | `nfs4_update_changeattr` (`fs/nfs/nfs42proc.c`). |
| write | `nfs_getattr` first writes the file's dirty pages and waits. |

So `acregmin` and its kin do not matter: they bound how long the client
trusts what *another* client changed. `nconnect` changes no order the client
relies on **[I]**. A delegation makes the client answer more by itself, for
its own changes, correctly. v7.3-rc7 adds directory delegations: the same.

**Exceptions:**

- The deferred `REMOVE` of question 4: it is not a call that returned.
- `softreval` (and `softerr`, which sets it): on a timeout `statx` returns
  the *cached* attributes with success
  (`fs/nfs/inode.c:__nfs_revalidate_inode`). dcfs would record them as read
  after its change. See question 8.
- Delegated times. A client with a write delegation of the new kind keeps
  mtime and ctime itself and sends them when it returns the delegation. The
  server vets them (`fs/nfsd/nfs4proc.c`, `nfsd4_vet_deleg_time`) and may
  store others. What dcfs recorded then differs **[I, M9]**. In v6.18 knfsd
  has it off by default (`NFSD_V4_DELEG_TIMESTAMPS`). In v7.3-rc7 the option
  is gone.

**FUSE passthrough works on an NFS file [I, M10].** `fs/fuse/backing.c`
asks for a regular file and a stack depth below the limit. NFS has depth 0.
Nothing in `fs/fuse/iomode.c` looks at the backing's type. The server of an
open opens the NFS file itself, as root (the `OPEN` it sends may be answered
by a delegation: not measured).
**Measured [M10]:** read, write and a shared mapping all go through the backing
(the server is asked for no `READ` or `WRITE`), for each open but an
`O_DIRECT` append, which the NFS client refuses with `EINVAL`: the server's
own open fails. After the server has closed its descriptor and its backing
id, the program's file still works; an unlink then renames the file, and the
`.nfs` file goes at the program's `close(2)`, or at the `munmap` of a mapping
whose descriptor is closed, but only once nothing is dirty: a write after the
unlink keeps it until writeback, as the dirty page holds the open context.

**Size and mtime** differ from the row only while the file is open for
writing, or mapped, and then the row is unknown, as on ext4. But one comment
is false on NFS: "a `statx` of a held descriptor costs no disk access"
(`FillReleasedAttrs`, `ReadAttrsFromFd`). There it writes the file's dirty
pages to the server and waits. That is the native cost of a stat on NFS too.

**Cost of a cold listing, per regular file [M11]:** the lookup and the
attributes come with the `READDIR`. Then one `OPEN` (or an `ACCESS`, with a
delegation; a `CLOSE` each on 6.12 only) for a generation that never comes,
one `GETACL`, and one `LISTXATTRS`, which the first reading missed. The last
three are waste.
`FromDirEntry` also calls `fstatfs`, an RPC, though only on the error path.

## 6. Credentials

| Matter | Finding |
| --- | --- |
| ids sent | `sec=sys` sends the fsuid, the fsgid and at most 16 groups (`net/sunrpc/auth_unix.c`). `AsCaller` sets exactly these, so the server sees the caller. |
| capabilities | Not sent. Only uid 0 is privileged on the server. The same natively. |
| more than 16 groups | Reads: dcfs's kernel uses all groups, and is more generous than a native mount. Changes: the server refuses, as natively. |
| `root_squash` | **Cannot work.** dcfs lists, reads and changes modes as root (`ApplyMode`), and opens files as root. Required: `no_root_squash`. |
| `all_squash` | **Cannot work** (question 3, "Permission"). The old README text does not say so. Add it. |
| `sec=krb5` | Changes as the caller would use the caller's ticket. dcfs's own work as root uses the machine's, which most servers map to nobody **[I]**. Not supported at first. Say so. |
| writes through passthrough | Sent as root, as the open is dcfs's. A server that exempts root from quotas does so here. ext4 has the same today. |

Needed: nothing in the code, except the ACLs. To document: `no_root_squash`,
no `all_squash`, `sec=sys`. dcfs cannot test for a squash without writing to
the export.

## 7. Durability

| Call | On an NFS client |
| --- | --- |
| `fsync` of a file | Sends the dirty pages, then `COMMIT`, and returns the error (`fs/nfs/file.c:nfs_file_fsync`). |
| `fsync` of a directory | **Does nothing, returns 0** (`fs/nfs/dir.c:nfs_fsync_dir`). |
| `syncfs` | The generic path: all dirty pages, and a `COMMIT` per file (`nfs_write_inode`). Then the superblock's error since the descriptor last asked (`fs/sync.c`). |

**Is the no-op right?** Yes, with a `sync` export. knfsd makes a create, a
remove or a rename durable before it answers (`fs/nfsd/vfs.c:commit_metadata`,
only if `EX_ISSYNC`). With `async` it does not, and the 2026-10-17 note about
`async` covers that.

**A failed background write** is kept in two places: the file's mapping and
the superblock (`fs/nfs/write.c:nfs_mapping_set_error`). `syncfs` on dcfs's
long-lived mount descriptor reports it once, so the sync point keeps the
dirty rows. That holds as it is. `SyncfsMadeDurable`'s extra fsync of the
root proves nothing on NFS, and costs nothing.

**The start's and the stop's assumption** (same boot and same mount: carry
the dirty rows) holds for data. The pages live in the client, which outlives
dcfs, and the client sends uncommitted writes again after a server restart.
It fails in one place: a stop closes the descriptors of removed files, and
their directories change after the clean flag is written. The mark of
question 4 covers it.

**What F3061 needs for NFS** (fsyncs on one timer, not a `syncfs` on a
request):

- Changes of names and attributes need no fsync. The server had them durable
  when it answered. A directory's fsync is free and does nothing.
- Written files need theirs. After the kernel's own writeback most of it has
  been committed already.
- An fsync reports errors of its own file only. A file whose inode the client
  dropped took its error with it. The superblock's record has it, and only
  `syncfs` reads that. So either the descriptor is held from before the
  write, or the error is lost.
- Opening a file only to fsync it is an `OPEN` and a `CLOSE`.
- During an outage a timer's fsync blocks the one thread, with it every
  cached answer. Today only a request can do that.

## 8. The rulings of 2026-10-17

| Ruling | Now |
| --- | --- |
| Identity is `f_type` plus the root check, NFS only | holds |
| No backing name, no mountinfo source | holds |
| Exclusive access | holds; strengthened by russ, 2026-12-20: changes behind dcfs are assumed not to happen |
| Unique, fixed fsid per export | holds |
| No replica swap while dcfs runs | holds |
| The server's handle changes when a number is reused | holds |
| `no_root_squash` | holds; add no `all_squash` |
| `async` exports: delete the cache after a server crash | holds |
| Phase 14's generation is a digest of the handle | untouched: random generations stand (`fuse_gen`), and nothing here needs the abandoned FUSE work |
| Infinite entry and attribute timeouts | fine, once question 4 is fixed: 0 for a directory marked as in question 4 |
| **Soft mounts: neither refused nor advised against** | **its reason fails** |

The reason given was that a timeout is an ordinary backing error: unknown
before, probed again after. Two things are wrong with it:

- A request that timed out may still be on its way. The server can carry it
  out *after* the new probe. dcfs then holds a wrong answer as known. Nothing
  bounds the delay **[I]**. `ReresolveAfterFailure` probes at once.
- With `softerr` or `softreval` the probe itself may be the client's old
  answer (question 5).

That breaks AGENTS.md's rule that nothing rests on finishing in time. A hard
mount, the default, has neither. One exception, not on v6.12: with
`fatal_neterrors` set, the default outside the first network namespace, a
lost network is an error on a hard mount too. mountinfo shows it.

Killing the daemon during a call on a hard mount leaves the first problem for
a moment: the next start may probe before the server has done the last
request **[I, M12]**.

An outage on a hard mount is as described: the one thread waits, and with it
every cached answer, and only a kill ends it.

## 9. Tests

**Exist.** `//test/qemu:nfs_backing_test` pins the identity facts on
NFSv4.2: no UUID, `f_fsid` 0, handles, a server restart, a moved export, a
changed fsid, one fsid number twice. It is a shell script. It stays, and does
not grow. `device_id_fault_test.cc:NfsIsRefusedBecauseItHasNoFilesystemUuid`
pins the refusal. The identity model has its NFS cases (`MC_ident_net` and
its known bugs), and they match today's code, the unsound parent check
included. On v6.12 the client has no birth time at all (no
`NFS_INO_INVALID_BTIME`), so there the handle alone decides, as designed.

**Asked for by 14.10b:**

| Test | Now |
| --- | --- |
| unit tests of the identity, of jfs still refused, `EOVERFLOW`, the parent check | right |
| the transient `ESTALE` window, and what it does to a held descriptor | right; now also for written-file holds, which would answer `ESTALE` until `FORGET` |
| dcfs on a loopback mount: contents, warm pass without a round trip, write-through, restart, recycled inode | right |
| server restart on a hard mount | right |
| the same on a soft mount | goes, if soft mounts are refused |
| fsid changed while running; identity at start | right |
| systemd `_netdev` line | right; the cloud image has the NFS programs now (`test_needs.txt`, `deployment_systemd_test`) |
| mutations showing that each test can fail | right |

**New kind.** Guest tests in C++, on `test/qemu/guest/nfs_server.h`, which
starts knfsd. It offers NFSv3 and 4.0 today and needs 4.2. Each behaviour
test compares dcfs over NFS with the same steps on a second NFS mount of an
equal tree: that is "as the backing". Counts come from
`/proc/self/mountstats`, never from time.

## Measurements to make

Each is one case of a new `kernel_facts_nfs_test` (C++), on 6.18.

| | Fact |
| --- | --- |
| M1 | `open_tree` clone of an NFS mount and of an automounted child: opens by handle, and its mount id. |
| M2 | A `crossmnt` child in the clone: its `statx`, and `ENODEV` for `O_RDONLY`. The guest must allow one WARN, or the case asks only for the attribute. |
| M3 | Open by handle `O_RDWR` with a cold dentry cache: works on 4.2, 4.1 and 3; on 4.0 there is no handle at all (measured). |
| M4 | A server that is full: the error comes at `close` of a `dup` while a passthrough file wrote. |
| M5 | The ACL example: natively refused, mode 0640 seen by the client. |
| M6 | Unlink with a descriptor on a nameless dentry: a `REMOVE` and no rename; then `statx` and a read, before and after a server restart. |
| M7 | A long queue of forgets, then an `rmdir`: which is served first. |
| M8 | A lookup of a `.nfs` name waits for the `REMOVE` under way. (Measured: it does not.) |
| M9 | mtime after a write, before and after the delegation goes back (7.3-rc7). |
| M10 | Passthrough read, write and `mmap` on an NFS file. |
| M11 | The RPCs of one cold listing, per file. |
| M12 | A request in flight when its caller is killed: done or not after the next lookup. |

## (a) What must be built, in order

NFS stays refused until step 10. To make steps 3 to 9 testable, step 2 moves
the refusal from the library to one line in `main.cc`: the library then runs
on NFS in unit tests in a guest, and no test-only switch is needed.

| | Step | First failing test |
| --- | --- | --- |
| 0 | `kernel_facts_nfs_test`: M1 to M12 | the facts themselves; one that fails changes this plan |
| 1 | One filesystem per database: drop the device from handles, rows and `MountFds`, and delete `filesystems` and its purge | none: a deletion. The old tests of it go with it |
| 2 | `SourceIdentity` with its NFS kind; the `EOVERFLOW` text; the refusal moves to `main.cc` | the identity of an NFS mount is `nfs`; jfs is still refused |
| 3 | The parent check (item 4). Done | a parent whose `statx` says `ESTALE`: the child gets `EIO` and keeps its row |
| 4 | An automount point is a boundary stub | listing a directory with a `crossmnt` child works and shows it |
| 5 | No generation read, no `system.nfs4_*` in the cache, access times `kNever` | mountstats: no `OPEN` in a listing; the ACL after a chmod is the backing's |
| 6 | Model: a removal that changes the parent again (done: `formal/nfs_removal.tla`); and a syscall that fails after the target went to a `.nfs` name, with the count up (to do, before 7) | a known-bug configuration of today's code that violates the listing's invariant |
| 7 | Removal on NFS: the three rules of question 4, one landing each: open by name; close before the change; the mark, with the count read in the namespace that dcfs holds alone (made at the start) and also after a failed rename | the directory's mtime and listing after `rm`, equal to a native mount's; a file open in a program reads on after an unlink with a cold dentry cache |
| 8 | `Flush` flushes the backing | `close` on a full server returns what a native `close` returns |
| 9 | Permissions under an ACL (question R2) | the group member of M5 is refused through dcfs |
| 10 | The start: refuse NFS other than 4.1 and later, and soft mounts (R1, R3); remove the refusal; README, which asks for `no_subtree_check` (row F3075). Then `nfs_removal_test` and the ACL guests run the daemon as every guest test does, and `test/qemu/guest/in_process_mount.cc`, a second way to start dcfs that is there only while the daemon refuses NFS, goes; the NFS harness (F3064) lands with it. NFSv3 follows (F1628) | the end-to-end guest test: contents, warm pass, restart, outage, changed fsid |
| 11 | The systemd line on a real NFS mount | the unit order at boot |

What step 10's start must also settle (2026-12-24, from step 9's reviews):

- `root_squash`, the default of an export: dcfs would refuse everybody
  everything. **Done** (2026-12-26, dcfs/nfs_client.h, `RefuseSquashedRoot`):
  `removexattr` of a `user.` name that nobody has, by root on SOURCE's root, is
  `EACCES` of a squashed root alone, if asked with credentials that the client
  knows nothing of yet: for those that it has asked about, as an open does, it
  says `EACCES` itself for a read-only export or an immutable directory too. An
  immutable directory gives `EPERM`, so that is no sign, and `faccessat` is not
  needed. A root that the user it is taken for may write,
  a read-only export or mount, and NFSv4.1, which has no user xattrs, are not
  seen: the log's line at the first refusal remains
  (`kernel_facts_nfs_test`, `ARemovalOfAnXattrTellsASquashedRoot`).
- Ids as numbers. The checks as the caller, the ACLs and the removal of
  setuid rest on them. Two Linux machines with `sec=sys` send numbers. Refuse
  the two certain signs of names, `sec=krb5*` and
  `nfs4_disable_idmapping=N`; the README asks for the rest. With names, an
  idmapd whose nobody group is another than nogroup could have dcfs change a
  file's group, and a name the server does not know fails a write (`EINVAL`).
- The path through a directory not everybody may search: row F3093, russ's.
- `O_DIRECT` with `O_APPEND`: `EIO` through passthrough, `EINVAL` natively.

Steps 1 and 3 are worth having without NFS. Step 7 is the large one.

## (b) Defects in the old design

1. It never mentions `.nfsXXXX`. Its claim that the handle protocol carries
   over unchanged is wrong (question 4).
2. It never mentions who decides permission. Mode bits alone are not enough
   on NFSv4, and can let in a caller the server refuses (question 3).
3. A child filesystem is to be recognised by its mount id. In an `O_PATH`
   probe nothing about the mount changes. The signal is
   `STATX_ATTR_AUTOMOUNT` (question 2).
4. Soft mounts are called harmless (question 8).
5. Errors that NFS reports at `close` are lost (question 3).
6. "`open_by_handle_at` works" was measured with `O_PATH` and NFSv4.2 only.
   On NFSv4.0 a real open cannot work.
7. `all_squash` is missing from the requirements on the server.

## (c) Questions for russ

**R1. Refuse a soft mount at the start?** Recommendation: yes, refuse
`soft`, `softerr` and `softreval`, which mountinfo shows, and name `hard` as
the remedy. This changes your ruling of 2026-10-17 ("neither refused nor
recommended"). Its reason does not hold: after a timeout the server may still
do the change, after dcfs has looked. Hard is the default.

**R2. What about files with an access list on the server?** The kernel
cannot see the list over NFSv4 and would decide by the mode alone, which can
let in someone the server refuses. Recommendation: dcfs reads the list when
it first meets an object. If it says more than the mode does, dcfs shows the
mode narrowed to what the list gives the owner, the group and everyone, and
logs it. No one gets in who should not. Users named in the list lose access
through dcfs, and README says so. The other ways: refuse such objects; or
only ask the administrator to have none, which leaves a silent hole.

**R3. Only NFSv4.1 and later at first?** Recommendation: yes. NFSv4.0 cannot
open files the way dcfs needs. NFSv3 could be added later, at the cost of a
second set of tests.

Settled without asking: `.nfs` names are shown as NFS shows them ("behave
like the backing"); a child filesystem is a stub (one instance per
filesystem); the stop sends nothing to the server.
