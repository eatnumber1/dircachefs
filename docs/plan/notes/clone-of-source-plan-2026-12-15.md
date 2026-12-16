# Serving a clone of SOURCE, and subvolumes without stubs: slice plan

2026-12-15. Planning only: nothing here is built. It covers row F1346
steps (b) to (e), and F1446 item 3. The design is `docs/design.md`,
"Subvolumes and the clone of SOURCE (planned, not built)", and the model
that landed in 04f92539b (`formal/ident.tla`; `formal/README.md`, "The
identity model").

## The ruling

russ, 2026-12-15, verbatim: "I think we can remove all of that, including
the mount rejection. Since dcfs is (or will be?) going to make a copy of
the mount in a namespace, it doesn't matter if there's submounts. The only
thing that will come with it then is subvolumes (which we should test!),
and needs to get deterministic stubs (no longer in the database) per the
plan. Under that model, dcfs just always mounts against a filesystem's
directory, not a vfs directory. Then the administrator can set up bind
mounts over dcfs to create whatever hierarchy they want."

What this plan takes from it:

- dcfs reads the backing only through a non-recursive
  `open_tree(OPEN_TREE_CLONE)` of SOURCE, made private with
  `mount_setattr`. No mount below SOURCE is in the clone, so a directory
  the host has a mount on is served as the directory it covers.
- The start-time refusal (`RefuseMountsBelow`) goes. The runtime detection
  of mounts goes too: no mount can appear in a private clone (but see Q1).
- A btrfs subvolume below SOURCE is still a boundary. It is still a stub:
  listed, `stat`ed, and refused inside (`ENOTSUP`), so that an
  administrator can bind-mount over it. But its identity is derived and
  not stored: nodeid 2^63 + tree id, and a generation of 32 bits of a hash
  of its uuid, never 0. This matches `formal/README.md`: "a subvolume is a
  directory nobody unlinks through dcfs and nothing is ever made in".
- The `stubs` table, `cache_state.last_stub_id` and `cache::SetRefused`'s
  stub bookkeeping go, with no migration. Plan step 23.13
  (`docs/plan/phases/23-semantics-gaps.md`) and its reconcile design are
  superseded. Its acceptance criterion, russ's layout, is kept and
  restated below for the new model.

## 1. What the code does today

Citations are by symbol, at bd3c6f37d.

### Start-time refusal and `mounts_below`

- `dcfs/main.cc:PrepareDaemon` calls `RefuseMountsBelow(args.source)`.
  The comment after it reasons from that ("With nothing mounted below
  SOURCE (RefuseMountsBelow) ...") for the stack depth. With the clone the
  reasoning still holds: every backing file is on the clone, so on
  SOURCE's superblock. Only the comment changes.
- `PrepareDaemon` also calls `RefuseIfForcedReadOnly(source_fd, ...)` and
  `BackingStackDepth(source_fd)`. Both look up the fd's mount id in
  `/proc/self/mountinfo` (`dcfs/mounts_below.cc:ForcedReadOnly`,
  `dcfs/mounts_below.cc:BackingStackDepth`). The clone lives in an
  anonymous mount namespace, so it is **not in the caller's mountinfo**:
  `ForcedReadOnlyIn` would answer "not listed, false", and `StackDepthIn`
  "unknown". **Invariant:** both must keep running on the descriptor
  opened on SOURCE's own mount, never on the clone.
- `dcfs/mounts_below.{h,cc}`:
  - Goes: `MountsBelow`, `MountPointsBelow`, `RefuseMountsBelow` and
    `Canonicalize`, which only `MountsBelow` uses.
  - Stays: `UnescapeMountinfoPath` (used by `dcfs/mount_dcfs.cc`, which
    reads the mount point field of mountinfo), `ForcedReadOnly*`, and
    `StackDepth*`/`BackingStackDepth`, which `dcfs/dir_cache_fs.h`
    includes and uses (the backing stack depth Init() declares).
  - The file's header comment ("dcfs requires exactly one backing
    filesystem below SOURCE") is rewritten. Renaming the file (say,
    `mountinfo.{h,cc}`) is optional and belongs to the deleting slice.
- `dcfs/mounts_below_test.cc`:
  - Go: `MountsBelowTest.NothingBelowAPlainDirectory`,
    `ReportsATmpfsMountedBelowTheSource`,
    `AMountOnTheSourceItselfIsNotReported`, `NestedMountsAreAllReported`,
    `AMountPointWithSpecialCharactersIsReportedByName`,
    `ThePathIsCanonicalizedFirst`, `ASourceThatDoesNotExistIsAnError`,
    `TheRootSourceSeesTheGuestsMounts`, and every
    `MountPointsBelowTest.*`.
  - Kept, but rewritten to call `UnescapeMountinfoPath` directly:
    `OctalEscapesAreDecoded`, `ABackslashThatIsNotAnEscapeIsKept` and
    `ASourceNameThatNeedsEscapingStillMatches` (as an escape case). They
    are the only tests of the decoder that `mount_dcfs.cc` still uses, so
    deleting them would lower coverage.
  - Stay as they are: `ForcedReadOnly*` and `StackDepthIn*`.
- `test/qemu/test_needs.txt`, the row of `//dcfs:mounts_below_test`
  (overlay module): stays while the `StackDepth` tests stay.

### Runtime boundary detection (`backing.cc`)

- `dcfs/backing.cc:IsBoundary`: true for a directory child whose `st_dev`
  differs from its parent's (a btrfs subvolume) **or** whose mount id
  differs (a mount). In a private clone the mount-id half can fire only in
  the window described under Q1.
- `dcfs/backing.cc:RefuseReservedIno` (called by `ProbeObject`, `Probe`
  and `ParentOf`): it keeps refusing any backing inode number at or above
  2^63. The range now belongs to subvolume nodeids instead of stub
  nodeids. It stays; only the wording changes.
- `dcfs/backing.cc:LogRefusedBoundary`: its text says "mount point or
  subvolume boundary" and "mount another instance there". It becomes
  subvolume-only. The `FUSE_ATTR_SUBMOUNT` comment in it moves to
  design.md or goes.
- `dcfs/backing.cc:ProbeChild`: a boundary (the `IsBoundary` branch)
  returns `refused` with the boundary root's statx. This is where the
  subvolume's tree id and uuid get read (`BTRFS_IOC_GET_SUBVOL_INFO`).
- `dcfs/backing.cc:PopulateDirectory`: it collects `refused_names`, and
  its phase B calls `cache::SetRefused`, which writes a stub row.
- `dcfs/backing.cc:WithStub`: `EAGAIN` when no stub could be recorded.
  With a derived nodeid there is always one, so this goes.
- `dcfs/backing.cc:LookupOrPopulate`: a `kRefused` dentry is answered
  from the cache.
- `dcfs/backing.cc:ResolveName`: `SetRefused` again.
- `dcfs/backing.cc:StartupPurge` and its comment ("the startup check in
  main.cc already refuses to start at all if a real mount lies below
  SOURCE"). The comment changes. The purge itself only forgets
  `filesystems` rows of old databases. With no migration (a cache of the
  old schema starts fresh, below) it has nothing left to do. Deleting it
  is optional, in the docs and dead-code slice.
- `dcfs/file_handle.cc:FileHandle::FromDirEntry`: it has a branch for an
  entry whose mount id differs from its directory's. In the clone this is
  dead code except in the Q1 window. Keep it or delete it together with
  `IsBoundary`'s mount half, by Q1's answer.

### Stubs in the cache

- `dcfs/metadata_cache.h`: `kFirstStubId`, `kFirstStubNodeid`, `IsStub`;
  `LookupResult::Kind::kRefused` and its `id`; `StubRow`; `GetStub`;
  `SetRefused`; and the comment of the forgetting of refused dentries
  (`ForgetNegativeDentries`).
- `dcfs/metadata_cache.cc`: the stub time comments (in `BindAttrs` and
  `GetStub`); `Lookup`, which returns `kRefused` with
  the stub; `GetStub`; `ListDir`, which merges stubs; `SetRefused` (the
  high-water mark).
- `dcfs/sql_statements.h`: ListDir's `LEFT JOIN stubs`, `kSqlGetStub`, the
  stub lookup, update and insert statements, the `last_stub_id` reads and
  writes, and their entries in the statement list.
- `dcfs/schema.sql`: `cache_state.last_stub_id`; the `refused` state's
  text in `dentries`; index `dentries_refused`; table `stubs` and
  triggers `dentries_unrefused` and `dentries_refused_deleted`.
- `dcfs/migrate.{h,cc}`: the v3->v4, v4->v5 and v6->v7 steps build
  `stubs`. There is no migration (russ, 2026-12-10, "We haven't shipped
  dcfs yet, so schema migrations are not yet necessary."), so the new
  version (8) treats any older cache as one to start fresh. Simplest: the
  version steps go, and `Migrate` of any version below 8 recreates the
  cache. `migrate_test.cc` has 53 stub matches; its upgrade tests go with
  the steps.
- `dcfs/testonly/invariant_checker.cc`: the `stubs` rowids it collects,
  its queries joining `stubs`, and `InvariantChecker::CheckStub`. It
  checks stub rows against dentries; replace it with a check that a
  `refused` dentry carries a tree id (see the dentry shape below).

### Stubs in the request layer (`dcfs/dir_cache_fs.{h,cc}`)

- `dcfs/dir_cache_fs.h` declares `DirCacheFS::RefuseStub` and
  `stubs_logged_`.
- `dcfs/dir_cache_fs.cc`:
  - `RequireAttr` reads the stub row (`ESTALE` if it is gone).
  - `RefuseStub`; `EntryFor` to `StubEntry`.
  - `Setattr`; `Lookup` inside a stub, and `..` from the stub row's
    parent.
  - `Readlink`, `Mknod`, `Mkdir`, `Unlink` and `Rmdir` (`EBUSY` for the
    stub itself), `Symlink`.
  - `Rename` (`EXDEV`); `Link` (`EXDEV`).
  - `Open`, `Opendir`, the listing's `st_ino`, `Readdir` and
    `Readdirplus`, `Fsyncdir`.
  - `Statfs` (the root answers for a stub), `Setxattr`, `Getxattr`
    (`ENODATA`), `Listxattr`, `Removexattr`, `Create`, `Ioctl` (`ENOTTY`),
    `Tmpfile`.

  These refusals stay as behaviour. What changes is how a nodeid is known
  to be a subvolume's (at or above 2^63, which `IsStub` already tests
  through the sign) and where its attributes come from (a live probe, not
  a row). "Types over comments": a `SubvolumeNodeid` (or a variant
  returned by one decode of the kernel's `fuse_ino_t`) in place of
  `IsStub` on an `InodeId`.
- `dcfs/protocol_events.h` (`Probe::Kind::kRefused`,
  `LookupOutcome::kRefused`) and `dcfs/testonly/trace_recorder.cc` (its
  cases for them): these stay while the dentry state stays. The
  recorder's one `IsStub` call follows the nodeid type.

### The NFS export path (file handles for subvolume roots)

The kernel's FUSE export operations encode nodeid and generation
(`fs/fuse/inode.c:fuse_encode_fh`, Linux v6.18). To decode a handle whose
inode it no longer holds, the kernel sends `LOOKUP(nodeid, ".")`
(`fuse_get_dentry`). To reconnect a directory, it sends
`LOOKUP(dir, "..")` (`fuse_get_parent`).

Today:

- `"."` of a stub nodeid is `EntryFor` to `StubEntry`, from the stub row
  (`dcfs/dir_cache_fs.cc:DirCacheFS::EntryFor`). It survives a restart
  because the row persists, but not a cache wipe (the row is gone, so
  `ESTALE`).
- `".."` of a stub is its row's parent (`DirCacheFS::Lookup`).

In the design, the subvolume's handle survives a wipe and a power loss
(`SubvolServedWhileLive`). So `"."` of a nodeid at or above 2^63 with tree
id T must:

1. build a btrfs handle `{objectid 256, root_objectid T, generation 0}` of
   type `FILEID_BTRFS_WITHOUT_PARENT` and `open_by_handle_at` it on the
   clone's mount fd;
2. check that the result is a subvolume root of tree T
   (`BTRFS_IOC_GET_SUBVOL_INFO`);
3. check that it lies below SOURCE: walk `openat(fd, "..")` up to the
   source root's identity, or to the filesystem's top, which means "not
   below". This is the check F1346 step (c) asks for. A root caller's
   `open_by_handle_at` does no subtree check
   (`fs/fhandle.c:may_decode_fh`, Linux v6.18), and a subvolume's
   generation is predictable from its uuid;
4. reply with generation `SubGen` (the uuid hash).

On a non-btrfs SOURCE, a nodeid at or above 2^63 is `ESTALE`. `".."` of a
subvolume root is `openat(fd, "..")`, identified like
`dcfs/backing.cc:ParentOf` does for directories.

Where the handle tests are today:

- `test/qemu/guest/handles.sh` (`handles_test`, ext4 only, so no
  subvolumes).
- `test/qemu/guest/nfs.sh`, the checks `boundary-*` and
  `nfs-boundary-crossmnt`, `nfs-boundary-listed-as-stub` and
  `nfs-boundary-inside-fails`. These use a **mount** below SOURCE made at
  runtime, which the clone no longer shows; see the test table.

### Guest tests that exercise mounts or stubs

Each row names the checks by their test names (the scripts' `pass`/`fail`
names), which is how to find them.

| Where | What it asserts today | Under the clone |
|---|---|---|
| `readonly.sh` `startup-refuses-submount` | refused start with vdc below SOURCE | flips: start succeeds, the covered directory is served (its own file visible, vdc's not) |
| `readonly.sh` `boundary-*` (vdc mounted after start) | stub listed, `stat` gives a directory, `ENOTSUP` inside, one ERROR | flips: the covered directory, writable, no ERROR |
| `boundary.sh` whole (target `boundary_test` in `test/qemu/BUILD.bazel`) | stub checks for a runtime mount (`check_stub mount d mp`), and on btrfs for a subvolume; `restart-same-ino`; `covered-hidden` | the mount half is gone (it inverts to the clone test, S4a). The subvolume half moves to the C++ `subvolume_test` (S5a); `boundary.sh` and its target are deleted |
| `create.sh` `mkdir-boundary-refused`, `link-into-boundary`, `boundary-listed-as-stub`, `boundary-error-logged-once`, `btrfs-subvol-*` (and the `expected_skips` of target `create_test`) | create-family refusals at a runtime mount and a subvolume | the mount half goes (no boundary). The subvolume half is a duplicate of `subvolume_test`'s refusals: delete it ("a behaviour is tested one way") |
| `rename.sh` `rename-boundary-refused`, `rename-into-boundary`, `rename-stub-exdev` | the same for rename | the mount half goes; the subvolume rename refusals live in `subvolume_test` |
| `nfs.sh` `boundary-*`, `nfs-boundary-*` | boundary stubs over NFS | the mount half goes. Subvolume handles are tested in `subvolume_test` through the same export operations |
| `mount_dcfs.sh` `bind-file-below-refused` | a file bind-mounted below SOURCE refuses the start, naming it | flips: the start succeeds and the covered file is served |
| `mount_dcfs.sh` `bind-no-extra-mount`, `bind-keeps-the-real-mount-busy`, `bind-remount-ro-gives-erofs` | one mount at `$SRC`; umount `EBUSY`; a superblock remount ro gives `EROFS` | stay true (the clone is not in mountinfo; dcfs holds the original; a superblock remount reaches the clone). The comment "(no clone ...)" changes |
| `test/qemu/BUILD.bazel`, the trace tests' `"rename"` and `"create"` entries (cuts `"boundary"`, `expected_skips` `btrfs-subvol-*`) | trace tests cut the boundary sections | follow the script edits |
| `dcfs/dir_cache_fs_test.cc` (the fixture's `mounts_below_`) and its 137 stub matches; `backing_test.cc` (36); `metadata_cache_test.cc` (85) | unit tests mount tmpfs below the source to make boundaries, and test stub rows | the fixture must read through a clone too (`backing::CloneSource`, shared with `main.cc`), or its tmpfs mounts stay visible. Tests of mount stubs go; tests of subvolume stubs move to derived ids |

Changed expected values in these files need `Weakens:` trailers that cite
the ruling. Main judges them (none is under `dcfs/` except the unit
tests, which go to russ per Main's standing rule).

## 2. Kernel facts to pin first

Each fact is one test case. Kernel citations are at Linux v6.18
(`git -C ~/Sources/linux show v6.18:PATH`) unless another version is
named. The guest kernel is 6.18; the 6.12 environment (test environments
plan) runs them too where it exists, because Q1's fact differs by
version.

### `kernel_facts_clone_test.cc` (new; ext4, xfs, btrfs)

C1. **A non-recursive clone has no submounts.**
`open_tree(fd, "", OPEN_TREE_CLONE | AT_EMPTY_PATH)` without
`AT_RECURSIVE` clones only SOURCE's mount
(`fs/namespace.c:__do_loopback`: `clone_mnt(old, old_path->dentry, 0)`,
not `copy_tree`; `vfs_open_tree`, `open_detached_copy`). With tmpfs and an
ext4 vdc mounted below SOURCE, the clone shows at that name the covered
directory: its own file is visible, the mount's root is not, and the
`st_dev` and mount id are those of SOURCE's filesystem. This is F1346
(b)(vii).

C2. **The clone's descriptor is `O_PATH`** (`open_detached_copy`:
`dentry_open(path, O_PATH, ...)`). `open_by_handle_at` with it as the
mount fd fails with `EBADF` (`fs/fhandle.c:get_path_from_fd` via the
non-raw fd lookup, as design.md "File descriptors and handles" says).
`openat(clone, ".", O_RDONLY | O_DIRECTORY)` gives a mount fd that works.
Closing the `open_tree` descriptor while that directory fd is held leaves
the directory fd usable (`fs/namespace.c:dissolve_on_fput` unmounts the
detached tree lazily). dcfs holds both anyway; the test pins what it
relies on.

C3. **The clone is not in `/proc/self/mountinfo`.** It lives in an
anonymous namespace (`fs/namespace.c:get_detached_copy`). Pins the
invariant under `ForcedReadOnly`/`BackingStackDepth` above.

C4. **Propagation.**
- (a) After `mount_setattr` with propagation
  `MS_PRIVATE` on a shared SOURCE mount, a mount made below SOURCE in
  the host is not in the clone.
- (b) Without the `mount_setattr`, at 6.18 such a mount is not in the
  clone either: `fs/pnode.c:need_secondary` skips a mount in an anonymous
  namespace (`is_anon_ns`), from Linux v6.16. Before v6.15,
  `fs/pnode.h:IS_MNT_NEW` (v6.9 to v6.14) counted a mount in an anonymous
  namespace as new, and `fs/pnode.c:propagate_one` skipped it. Linux v6.15
  alone narrowed `IS_MNT_NEW` to `!(m)->mnt_ns` without the later skip
  (commit 064fe6e233e8, then 3b5260d12b1f at v6.16).
- So the window between `open_tree` and `mount_setattr` is real on 6.15
  only. F1346 (b)(ii) asked for it. The test asserts by kernel release:
  propagated on 6.15, not otherwise. See Q1.

C5. **Umount of the original with the clone held.**
- `umount` of SOURCE's own mount succeeds while only the clone is held:
  `fs/namespace.c:do_umount` and `propagate_mount_busy` count references
  to that mount only. The clone keeps reading afterwards, on the same
  superblock (F1346 (b)(i)).
- With an `O_RDONLY` descriptor also held on SOURCE as opened in the
  caller's namespace, the umount fails with `EBUSY` (the design's held
  descriptor; `SourceBusyWhileServing`).

C6. **A mount in the host blocks rmdir and rename through the clone.**
`rmdir` and `rename` of a directory the host has a mount on, made through
the clone (`unlinkat`/`renameat2` on clone fds), fail with `EBUSY`.
`fs/namei.c:vfs_rmdir` and `vfs_rename` call `is_local_mountpoint`;
`fs/namespace.c:__is_local_mountpoint` looks in the caller's namespace,
which is the host's (F1346 (b)(iii)). Unlink of a file the host has a
file bind on: the same, through `vfs_unlink`.

C7. **Mount flags.**
- The clone carries the per-mount flags SOURCE's mount had at clone time
  (`clone_mnt` copies `mnt_flags`): ro, nosuid, noexec, nodev, and the
  atime flags.
- A later `mount -o remount,bind,ro` of SOURCE's mount does **not** reach
  the clone.
- A superblock remount (`mount -o remount,ro`) does: writes through the
  clone get `EROFS`.

  See Q2. The `Context::atime` setting (design.md "relatime") is read
  from `statvfs` at start; it must be read from the clone.

C8. **Writes through the clone reach a covered directory.** A file
created through the clone in a directory the host has a mount on is in
the covered directory: invisible at that path in the host, and visible
there after the host's mount goes. This is what "served as itself" means
to a user; README says so.

### `kernel_facts_btrfs_subvol_test.cc` (new; btrfs vdb)

Everything is read through a clone of the test's btrfs directory.
`include/uapi/linux/btrfs_tree.h` defines `BTRFS_FIRST_FREE_OBJECTID`
(256) and `BTRFS_EMPTY_SUBVOL_DIR_OBJECTID` (2).

B1. **A subvolume root's `st_ino` is 256, and its `st_dev` is not its
parent's** (`fs/btrfs/inode.c:btrfs_getattr`:
`stat->dev = BTRFS_I(inode)->root->anon_dev`). Its mount id is the
parent's: a subvolume is not a mount.

B2. **The parent's `getdents` reports the subvolume's tree id as
`d_ino`**, not 256 (`fs/btrfs/inode.c:btrfs_real_readdir`:
`location.objectid` of a `ROOT_ITEM` key). dcfs shows 2^63 + T for both
`d_ino` and `st_ino`, so it differs from the native on both. Pinned so
the README note is accurate.

B3. **`BTRFS_IOC_GET_SUBVOL_INFO` on the subvolume root through the
clone** returns its `treeid`, `uuid`, `parent_uuid` and `otransid`
(`fs/btrfs/ioctl.c:btrfs_ioctl_get_subvol_info`).

B4. **`name_to_handle_at` of a subvolume root**, flags 0, gives type
`FILEID_BTRFS_WITHOUT_PARENT` with `objectid` 256 and `root_objectid` T
(`fs/btrfs/export.c:btrfs_encode_fh`).
- `open_by_handle_at` of it on the clone's mount fd reaches the subvolume
  root.
- So does a handle **built** from T alone with generation 0
  (`btrfs_get_dentry` skips the check for generation 0).
- A handle with `objectid` below 256 is `ESTALE` (`btrfs_get_dentry`).

B5. **No subtree check for root.** A handle of a subvolume outside the
clone's root, for example a sibling of SOURCE, opens as root through the
clone's mount fd (`fs/fhandle.c:may_decode_fh`, `vfs_dentry_acceptable`
without `HANDLE_CHECK_SUBTREE`). This is why the decode's "below SOURCE"
check is dcfs's to make. Pinned by S2 (it corrects this plan's first
guess): `openat(fd, "..")` from such a subvolume is `ENOENT`, not a walk
to its real parent (`fs/namei.c:follow_dotdot`, `path_connected`: the
clone's root is not the superblock's root). Inside SOURCE, `..` walks up
to the clone's root, whose `..` is itself. So S5b's walk ends at the
clone's root (below) or with `ENOENT` (outside).

B6. **A subvolume created under a held clone** (`BTRFS_IOC_SUBVOL_CREATE`
in the host, `fs/btrfs/ioctl.c:create_subvol`) is at once visible through
the clone with B1-B4's answers.
- Created, deleted and created again, it gets a higher tree id each time
  while the filesystem stays mounted
  (`fs/btrfs/disk-io.c:btrfs_get_free_objectid`), F1346 (b)(vi).
- A snapshot gets a fresh uuid, with its source's as `parent_uuid`
  (`fs/btrfs/transaction.c:create_pending_snapshot`), F1346 (b)(iv).

B7. **A subvolume deleted under a held clone**
(`BTRFS_IOC_SNAP_DESTROY` in the host;
`fs/btrfs/inode.c:btrfs_delete_subvolume`, which refuses only during a
send or with an active swapfile).
- Its name is gone through the clone.
- A descriptor dcfs held on its root keeps working until closed, and
  `GET_SUBVOL_INFO` on it still answers (pin what).
- `open_by_handle_at` of its handle is `ESTALE` (pinned by S2):
  `btrfs_get_dentry` fails with `ENOENT`, but
  `fs/fhandle.c:do_handle_to_path` turns every decode error but `ENOMEM`
  into `ESTALE`. dcfs needs no conversion of its own.

B8. **`rmdir` of an empty subvolume deletes it**
(`fs/btrfs/inode.c:btrfs_rmdir` calls `btrfs_delete_subvolume` for inode
256). dcfs keeps refusing `RMDIR` of a subvolume stub with `EBUSY`, which
is stricter than the native; pinned so the README states it.

B9. **Nested subvolumes and the placeholder.**
- A subvolume inside a subvolume: B1-B4 hold for it relative to its
  parent.
- A **snapshot** of a subvolume that holds a nested subvolume shows, at
  the nested name, an empty directory with `st_ino` 2
  (`fs/btrfs/inode.c:new_simple_dir`). Pinned by S2, correcting this
  plan's first guess: its `st_dev` is the superblock's `s_dev`, unlike the
  snapshot's and every subvolume's (its inode operations have no getattr,
  so `fs/stat.c:generic_fillattr` fills it); it reports no `STATX_SUBVOL`;
  `GET_SUBVOL_INFO` on it is `ENOTTY`. So a "st_dev differs from the
  parent's" test would call it a subvolume and the probe would then fail:
  S5c must recognise `st_ino` 2 before the boundary test (Q4).
- Its handle does not decode (`ESTALE`: objectid 2 < 256, B4). dcfs would
  record it as an ordinary directory whose handle cannot be reopened.
- Pin the native answers for listing it, `stat`, and `mkdir` and `rename`
  inside it (`fs/btrfs/inode.c:btrfs_rename` refuses).
  S5c decides dcfs's answer.

B10. **All-zero uuid**: F1346 (b)(v), whether `mkfs.btrfs` or
`btrfs-convert` can write a root item without a uuid. This is a separate
slice (S2b), because it needs the tools in the guest. Until it runs, the
all-zero-otransid branch is built only if the model's `ZeroUuid` case is
kept (F1346, question (1)).
**Answered (S2b, 2026-12-16):**
- No kernel writes an all-zero uuid. The kernel draws a random uuid for
  every new subvolume. Reading a root item draws one only for an item an
  older kernel wrote; a full-size zero uuid is kept as it is.
- btrfs-progs from v6.10 rebuilds the uuid tree, which replaces every
  zero uuid.
- Before v6.10, two kinds of root item were left with an all-zero uuid:
  - tree 5, by mkfs.btrfs v3.12 to v4.15 and by btrfs-convert;
  - btrfs-convert's image subvolume (`ext2_saved`).
- Only the image subvolume can be below SOURCE, and its otransid is 0,
  because nothing sets one on a root it did not make. Ruling (1) gives
  the low 32 bits of otransid, so it gives the fixed value the code
  already gives an all-zero uuid. No otransid branch is built.
- Pinned by `kernel_facts_btrfs_subvol_test`'s
  `AnAllZeroUuidIsReportedAndKeptAsItIs`.
- Modelled in `formal/ident.tla`: such a subvolume may appear at any
  time as the first on its tree id (`ZeroFirstOnTree`). One that follows
  another on its tree id is a limitation, since no writer makes one.

What the design relies on that needs no test: a real tree id is far
below the bound. As landed (S5a), T at or above 2^62 is refused with
`ENOTSUP`, so that subvolume nodeids 2^63 + T stay below 2^63 + 2^62,
where snapshot placeholders take their own counter-issued nodeids
(formal/ident.tla, PlaceBase and Servable). A unit test of the refusal is
enough.

## 3. The tests russ asked for

### `test/qemu/guest/subvolume_test.cc` (new C++ guest test)

Target `//test/qemu:subvolume_test`, a `qemu_cc_test` with `dcfs = True`,
disks `vdb` btrfs 320M, the checking daemon's counters (as
`by_hand_mounts_test.cc` in lane 70's b2c1cbdf6 uses), and
`//tools:testutil` (`btrfs-subvol-create`). Each case runs twice through a
fixture parameter: **cold** (a fresh database, nothing listed) and
**warm** (the same tree listed through dcfs, dcfs unmounted cleanly and
started again over the same database). Each case uses its own directory
names: the lane-70 draft's Cold and Warm reused names, which is a bug.

| Case | Asserts |
|---|---|
| `ListedAndStatedWithItsDerivedIdentity` | `readdir` lists `sv` with `d_ino` = 2^63 + T (T from `GET_SUBVOL_INFO` on the backing); `stat` gives a directory with `st_ino` = 2^63 + T; mode, owner and times equal the subvolume root's; ordinary siblings keep their backing `st_ino`. The FUSE generation (read with `name_to_handle_at` on the dcfs mount: the FUSE handle carries nodeid and generation) is nonzero and is the design's hash of the uuid |
| `RefusedInside` | `ls`, `stat`, create, `mkdir`, link and rename into it give `ENOTSUP`; rename of it gives `EXDEV`; `rmdir` gives `EBUSY`; `chmod` gives `ENOTSUP`; nothing reached the backing; one ERROR line per subvolume per run. These are `boundary.sh`'s subvolume checks moved here, once |
| `SameIdentityAfterRestart` | nodeid and generation are equal before and after a clean restart over the same database |
| `SameIdentityAfterCacheWipe` | equal after the database is deleted between runs, which a stub row could not give |
| `HandleSurvivesRestartAndWipe` | a handle from `name_to_handle_at` on the dcfs mount, taken before, opens with `open_by_handle_at` after a restart and after a wipe, with no cached inode (drop caches). This is the kernel's `LOOKUP(nodeid, ".")` path, the one knfsd uses, and it reaches the same subvolume (`fstat` gives the same `st_ino`) |
| `HandleOfDeletedSubvolumeIsStale` | after `btrfs subvolume delete` in the host, the old handle is `ESTALE`, also after a restart |
| `HandleOfRecreatedNameIsStale` | delete `sv`, create a new `sv` (a new tree id): the old handle is `ESTALE` and the new name has the new identity |
| `HandleOutsideSourceIsRefused` | SOURCE is a directory of the btrfs and `out` a subvolume beside it; a FUSE handle built for nodeid 2^63 + T(out) with `out`'s generation (predictable from its uuid) is `ESTALE`. This is the decode's below-SOURCE check, and it needs a raw FUSE handle (type and layout from `fuse_encode_fh`) |
| `NestedSubvolumes` | SOURCE contains `a` (a subvolume) and `a/b` (one inside it): `a` is a stub and `a/b` is unreachable (`ENOTSUP`). A second dcfs with SOURCE = `a` shows `b` as a stub with 2^63 + T(b). SOURCE being a subvolume itself changes nothing for its own files |
| `SnapshotPlaceholder` | a snapshot of `a` shows `b` as the empty directory of B9; dcfs answers as S5c decides (proposed: listed and `stat`ed with the backing's answers, and not `EIO`) |
| `CreatedWhileRunning` | with `d` listed and cached, a subvolume made in `d` in the host: after the kernel's entry and attribute timeouts, a lookup of the new name (an unknown dentry, or a relisting) gives a stub with the derived identity. It is never served as absent once seen |
| `DeletedWhileRunning` | a looked-up subvolume deleted in the host: `stat` of its nodeid gives `ESTALE`, and the name then resolves as absent after the parent is relisted |
| `WarmListingCost` | a warm listing of a directory holding subvolumes: how many backing reads it costs. The number is Q3's answer, asserted by the request counters (no timers) |

### `test/qemu/guest/deployment_test.cc` (russ's layout under the new model)

This is the acceptance test of 23.13, restated. Start from lane 70's
`by_hand_mounts_test.cc` (b2c1cbdf6): its counters barrier (`waitcount`,
with `STATFS` as the barrier), its bind checks and its cached-walk check.
Drop its scenarios C and D, which test the refusal.

Fix its known bugs:
- busybox `umount` has no `-R`: unmount the bind, then dcfs.
- Cold and Warm reuse names.

Target `deployment_test_<fstype>`: (a) on btrfs; (b) on ext4, xfs and
btrfs with an ext4 `vdc`. Each runs cold and warm.

- **(a) Subvolume.**
  - `/mnt/btrfs` holds `subvol` and files.
  - Then `mount -t dcfs -o dcfs.cache_db=... /mnt/btrfs /mnt/btrfs.cached`
    and `mount -o bind /mnt/btrfs/subvol /mnt/btrfs.cached/subvol`.
  - Reads, writes, creates and removals under the bind reach the
    subvolume both ways.
  - The cost counter shows zero FUSE requests for operations under the
    bind, except the one `LOOKUP` of the bind's own path walk.
  - The log has no "inside the boundary stub" line.
  - A second walk of the rest causes no backing reads.
- **(b) Submount.**
  - `vdc` mounted at `/mnt/btrfs/sub` **before** dcfs starts: there is no
    refusal.
  - The dcfs mount shows `sub` as the covered directory: its own file is
    there, and none of `vdc`'s.
  - `mount -o bind /mnt/btrfs/sub /mnt/btrfs.cached/sub` then serves
    `vdc` uncached, as in (a).
  - A variant mounts `vdc` **after** dcfs started, its name both looked
    up and not looked up before. This is the observation lane 70's draft
    made: dcfs kept serving the covered directory's cached contents, and
    the bind cost zero FUSE requests.
- **Order.**
  - `umount /mnt/btrfs.cached` with the bind on it gives `EBUSY` and both
    keep working.
  - The bind first, then dcfs: the daemon ends with status 0 and a clean
    shutdown.
  - `umount /mnt/btrfs` (SOURCE's own mount) while dcfs runs gives
    `EBUSY` (the held descriptor).
- **Restart.** Unmount the bind, then dcfs; mount dcfs, then the bind: a
  warm start, and every check again.

## 4. Slices in order

Each slice is one commit on main, gated, and lands alone. Sizes are diff
lines, tests included.

**S1. Clone kernel facts** (`kernel_facts_clone_test.cc` C1-C8, a
`qemu_cc_test` matrix over ext4, xfs and btrfs, tagged `manual` like the
other kernel facts and named in the weekly job).
- Prerequisites: none.
- Size: about 450.
- Risks:
  - C4(b) differs by kernel, so it is asserted by release. The 6.12
    environment may not exist yet; then 6.18 alone runs it and the 6.12
    branch waits for it.
  - The wrappers for `open_tree` and `mount_setattr`: glibc has had
    `open_tree` and `mount_setattr` since 2.36, but the guest's musl
    may lack them. Use `syscall(2)` in a `//dcfs:syscalls` wrapper, which
    S4a needs anyway. Then this slice carries the wrapper and its unit
    test (product code needs a failing test first: the wrapper's unit
    test is it).

**S2. Subvolume kernel facts** (`kernel_facts_btrfs_subvol_test.cc`
B1-B9, btrfs vdb).
- Prerequisites: S1's wrappers.
- Size: about 450.
- Risks:
  - B7's errno is unread until it runs.
  - B5 needs a subvolume outside the clone's root on the same disk:
    SOURCE must be a directory, not the btrfs top.

**S2b. All-zero uuid** (F1346 (b)(v)). Landed (46cd41b30): see B10's answer.
- Prerequisites: none. It may run after S5, since question (1) of F1346
  makes the otransid branch conditional.
- Size: about 200.
- Risks: `btrfs-convert` and `mkfs.btrfs --rootdir` may not be in the
  guest image.

**S3. Model: the lifetime model's stubs** (F1346 (e),
`formal/lifetime.tla`).
- `MC_lifetime_stubs` and `known_bugs/lifetime_stub_nodeid_reused` model
  a stub counter that a power loss rolls back. Replace them with derived
  nodeids: a tree id is not reused while the clone keeps the superblock
  mounted (S2's B6 pins it), and a known bug with reuse allowed.
- Also close the **model gaps** in `ident.tla`:
  - (i) The open_tree to mount_setattr window (C4) is not modelled: only
    the bug `shared_propagation` (no `mount_setattr` at all) is. Model
    the window, and whatever Q1 decides (refusal of a mount id that
    differs, or a clone made where propagation cannot reach).
  - (ii) The decode's below-SOURCE check is not modelled: there is one
    directory and no subvolume outside SOURCE. Add an outside subvolume,
    and a known bug without the check.
  - (iii) Subvolume creation and deletion while running **are** covered
    (`OobCreate` and `treeSeen`; `OobUnlink` of a subvolume name, which
    frees it). Nested subvolumes and the snapshot placeholder are not
    (one directory). Say so in `formal/README.md`'s abstractions, unless
    S5c's answer needs a model.
- Prerequisites: S2 for B6's fact (the model may land before, citing the
  kernel source).
- Size: about 300.
- Risks: state-space growth in `MC_ident_*` from (i) and (ii). Use a
  separate configuration for each.

**S4a. Read through the clone, and hold SOURCE.**
- Product:
  - `backing::CloneSource(source_fd)`: on a helper thread that has
    entered a fresh mount namespace with propagation private (Q1), make
    the clone (`open_tree`, then `mount_setattr` to private), then
    `openat(".", O_RDONLY | O_DIRECTORY)`. The daemon's request threads
    stay in the host's namespace: from the private one, `rmdir`, `unlink`
    or `rename` of a name the host mounts on after start would succeed and
    detach or move the host's mount (S1's
    `FromAPrivateNamespaceRmdirDetachesALaterHostMount`; S3's model
    property `HostMountsKept` and known bug
    `ident_requests_in_private_ns`). The test helper
    `test/qemu/guest/source_clone.h:CloneInPrivateNamespace` already
    works this way.
  - `PrepareDaemon` keeps the original fd as a `HeldSourceMount`, a type
    whose only uses are `ForcedReadOnly`, `BackingStackDepth` and holding
    it. The clone directory fd becomes the source mount fd (`MountFds`).
  - `Context::atime` is read from the clone.
- Test first:
  - flip `readonly.sh`'s runtime `boundary-*` checks to "the covered
    directory is served", which fails today (a stub);
  - add `mount_dcfs.sh`'s `umount`-of-SOURCE `EBUSY` with the clone (it
    already exists as `bind-keeps-the-real-mount-busy`: keep it);
  - move the `dir_cache_fs_test` fixture to `CloneSource`, so its tmpfs
    mounts are no longer seen. Its mount-boundary unit tests are deleted,
    with `Weakens:`.
  - Delete `boundary.sh`'s mount half and `create.sh`, `rename.sh` and
    `nfs.sh`'s mount boundary checks (one behaviour is tested one way: the
    flipped `readonly.sh` check is the one).
- `IsBoundary`'s mount-id half: per Q1.
- The start-time refusal stays in this slice.
- Prerequisites: S1.
- Size: about 350 product and 400 tests.
- Risks:
  - `fds-never-paths`: `open_tree` uses `AT_EMPTY_PATH` on the fd, so no
    path. `tools/repo_shape_fds_never_paths.txt` lists by-path functions;
    check it stays clean.
  - `dcfs/backing_syscalls_users.txt` and `tools/banned_symbols.txt` need
    the new calls.
  - The unit tests run in a sandbox mount namespace that must allow
    `open_tree`.
  - Passthrough: the kernel takes the backing file's mount from the fd,
    which is the clone. That is harmless, and `stacked_backing_test`
    covers it.

**S4b. Remove the start-time refusal.**
- Delete `RefuseMountsBelow`, `MountsBelow`, `MountPointsBelow` and
  `Canonicalize`, and their tests. Keep the unescape tests (section 1).
- Test first: `readonly.sh` `startup-refuses-submount` flips to a served
  start; `mount_dcfs.sh` `bind-file-below-refused` flips to the covered
  file served; `deployment_test` layout **(b)** lands here (red until the
  refusal goes).
- Prerequisites: S4a.
- Size: about 150 product (mostly deletion) and 600 tests
  (`deployment_test` with its (b) half; (a) is added in S5a).
- Risks: `deployment_test` is large. Land its helpers in the same commit
  as (b), or split the helpers out as test-only code first.

**S5a. Subvolumes with a derived identity, the stubs table gone.**
- Product:
  - a `refused` dentry no longer has a stub row; its identity comes from
    the probe (tree id and uuid through `GET_SUBVOL_INFO`);
  - `RequireAttr`, `StubEntry`, `RefuseStub` and `ListDir` serve a
    subvolume nodeid by its derived identity and a live probe (Q3);
  - schema v8 without `stubs`, `last_stub_id` or the stub triggers; any
    older cache starts fresh, and the migration steps go;
  - the invariant checker follows;
  - the generation hash must be **stable across processes, builds and
    versions**. `absl::Hash` is salted per process, so it is not a
    choice: use a fixed function of the 16 bytes (for example, the first
    32 bits of SHA-256, or a 128-to-32 XOR fold), with 0 mapped to a
    fixed nonzero value, and a unit test with known vectors.
  - T at or above 2^62 is refused with `ENOTSUP` (as landed; see above).
- Test first: `subvolume_test` cases `ListedAndStated...`, `RefusedInside`,
  `SameIdentityAfterRestart` and `SameIdentityAfterCacheWipe` (red: today
  the stub id comes from a counter and a wipe changes it), and
  `deployment_test` layout (a).
- Delete `boundary.sh` and `boundary_test`, and `create.sh`'s
  `btrfs-subvol-*` (with `Weakens:`, moved and not lost).
- Prerequisites: S2, S3, S4b.
- Size: about 700 (product -400/+250; tests +450). Split if it passes
  800: the schema v8 and fresh-start part first, with `migrate_test`, as
  its own landing.
- Risks:
  - `metadata_cache_test` (85 stub matches) and `dir_cache_fs_test` (137)
    churn.
  - The trace tests (`formal/trace_tests/`) that record a refused probe
    or lookup must still validate against `dcfs.tla`.
  - A cached complete listing must keep showing the subvolume without
    probing (Q3).

**S5b. Handles of subvolumes** (the NFS path).
- `LOOKUP(nodeid, ".")` for a subvolume nodeid (2^63 up to 2^63 + 2^62)
  with no row: build
  the btrfs handle, open it, check the tree id, check that it is below
  SOURCE, and reply with the derived generation; `ESTALE` on any failure.
  A deleted root's handle is already `ESTALE` (B7).
  `LOOKUP(nodeid, "..")` opens `..` and identifies it.
- The below-SOURCE check walks `..` from the subvolume's root, and every
  step must land on the clone root's `st_dev`; any other `st_dev`, or
  `ENOENT` (B5), answers `ESTALE` (S3's model: `Below`). It
  must not walk across subvolumes "up to SOURCE's identity": a client can
  build a handle for a subvolume nested in another below SOURCE, and the
  walk would accept it (S3's model property `OnlySourceDecoded`, known
  bug `ident_decode_crosses_subvols`).
- Test first: `HandleSurvivesRestartAndWipe` (red on the wipe),
  `HandleOfDeletedSubvolumeIsStale`, `HandleOfRecreatedNameIsStale` and
  `HandleOutsideSourceIsRefused`.
- Prerequisites: S5a.
- Size: about 400.
- Risks:
  - the `..` walk's cost and termination: bounded by depth within one
    subvolume; it ends at the clone's root (whose `..` is itself), at an
    `st_dev` change, or with `ENOENT` (B5).

**S5c. Subvolumes made or removed while running; nesting.**
- Test first: `CreatedWhileRunning`, `DeletedWhileRunning`,
  `NestedSubvolumes` and `SnapshotPlaceholder`.
- Product: probably small. Creation is the existing unknown-name path,
  and deletion is `ESTALE` from the live probe. The placeholder needs a
  decision (B9): as an ordinary directory its handle never reopens, so
  `OpenNode` gives `EIO` after an eviction. Proposed: recognise
  `st_ino == BTRFS_EMPTY_SUBVOL_DIR_OBJECTID` on btrfs at probe time and
  serve it as an empty, read-only directory with a nodeid derived from
  its parent's, or refuse it like a stub. If neither is simple, list it
  under Q4.
- Prerequisites: S5b.
- Size: about 300.

**S6. Docs and dead code** (no review).
- README: Limitations, the error table, "Instances, trees and
  boundaries", and the limitations on mounts below SOURCE and on
  subvolumes. Add the covered-directory
  semantics, mount flags (Q2), the `d_ino` and `st_ino` difference from
  the native (B2), the subvolume `rmdir` (B8), and handles lost after a
  remount for old root items.
- `docs/design.md`: "Why submounts are refused", "Boundary stubs" and the
  `last_stub_id` and `stubs` schema rows become history plus the new
  text. "Subvolumes and the clone of SOURCE" loses "(planned, not
  built)".
- `StartupPurge` and the `filesystems` machinery's comment.
- Close F1346 and F1446 item 3, and mark 23.13 superseded (a clerk's plan
  edit).
- Prerequisites: S5c.

## 5. Open questions for russ

**Answered (russ, 2026-12-15):**
- Q1: "Clone in a private namespace": dcfs enters its own mount
  namespace with propagation private before it clones, so no mount made
  outside can reach the clone on any kernel. Pin that as a kernel fact.
- Q2: "Accept and document": the clone takes SOURCE's mount flags at
  start; a filesystem-wide remount still applies.
- Q3: "Cache them": a subvolume root's attributes are cached like any
  directory's, so a warm stat or listing never touches the disk.
  Refined (russ, 2026-12-15, "Yes. Option 2."): writes inside a
  subvolume never pass through dcfs, so a cached root's mtime, ctime and
  size went stale. dcfs pins each subvolume root it has looked up with a
  held O_PATH descriptor; the kernel keeps that inode in memory and
  current, so GETATTR of the stub answers live from it without disk I/O
  (only the first stat after a start reads the disk). The database copy
  stays for listings of a parent whose subvolumes are not yet pinned.
  Slice S5d: model first, then the code.
- An idmapped bind of SOURCE over itself made at start, between the open
  and CloneSource, is a known, accepted race (russ, 2026-12-15: "Just let
  the race exist, but add a test to show that the race is present");
  pinned by
  `dcfs/backing_test.cc:ACloneOfAnIdmappedBindOverTheSourceIsAccepted`.
- Q4 stays open until S5c.
- Subvolumes made or deleted while dcfs runs: forwarding
  `BTRFS_IOC_SUBVOL_CREATE` and `BTRFS_IOC_SNAP_DESTROY` through dcfs, as
  write-through mutations of the parent, was chosen by russ on 2026-12-15
  and deferred on 2026-12-16 ("Let's defer creating and deleting subvolumes
  to later"). Until then a subvolume made on the backing in a directory
  dcfs has already listed is an out-of-band change, invisible until a cache
  wipe; in a directory dcfs has not listed it is seen, as
  `subvolume_test`'s `ASubvolumeMadeWhileRunningIsSeen` tests.

Q1. **Linux 6.15 propagates into the clone in a short window.**
Between `open_tree` and `mount_setattr`, a mount made below SOURCE in the
host can be copied into the clone on Linux 6.15 only (C4; corrected by
S1's review: 6.9 to 6.14 and 6.16 on never do this). The private
namespace russ chose closes it on 6.15 too. Choices:
- (a) Keep `IsBoundary`'s mount-id check as a guard: such a mount shows
  as a refusal with an ERROR naming the race and telling the administrator
  to restart dcfs. It is cheap and stays sound.
- (b) Make the clone where propagation cannot reach: in a thread that has
  done `unshare(CLONE_NEWNS)` and made its copy private, before
  `open_tree`. That is more code, with nothing left to guard.
- (c) Raise the minimum kernel to 6.16.

Recommended: (a).

Q2. **Per-mount flags no longer follow SOURCE's mount.** The clone takes
SOURCE's mount flags once, at start (C7). After that, a bind remount of
SOURCE's mount (ro, nosuid, noexec, noatime) no longer changes what dcfs
does. A remount of the filesystem itself (`remount,ro`) still does.
Accept and document? The alternative is re-reading the flags of the held
original mount at each write, a per-request cost that buys back only the
bind-remount case.

Q3. **Where a subvolume's listing comes from.** "No longer in the
database": the stub row goes. But a cached complete listing must still
show `sv`, with `d_ino` 2^63 + T.
- Proposed: the `refused` dentry keeps the tree id in the dentry row (a
  nullable column). That is not a stub, holds no nodeid counter, and is
  derived again at every probe. Attributes and generation come from a
  live `statx` and `GET_SUBVOL_INFO` at each `LOOKUP` and `GETATTR`
  (`ident.tla`'s `SubLookup`: "nothing is stored").
- Cost: a warm `readdirplus` or `stat` of a subvolume touches the backing
  (the root item and inode, usually in the page cache, but read from disk
  after a reboot).
- Is that acceptable, or should the root's attributes be cached as other
  rows' are? Caching would need an unknown state and the model's attribute
  rules for them.

Q4. Only if S5c finds no simple answer: what dcfs serves for the empty
placeholder directory a btrfs snapshot shows where a nested subvolume was
(B9).
