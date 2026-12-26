# Node ids from the backing: the design of phase 14, steps 1 to 5

Written 2026-12-25 for the Product session; the kernel citations were read,
not fact-checked. russ, 2026-12-25: "If it wasn't done already, I would like
it done." and, on the handles that v0.3.0 gave out: "No, you can invalidate
v o point three handles." Row F3168 tracks the steps. Where this note and
what came later differ, the later wins:

- Step 1 is on main; phase 14.12 says what the tests found, and corrects
  facts 7 and 8 below (EIO reaches a program as ESTALE; a forgotten
  directory also brings OPENDIR, READDIRPLUS or READDIR of its parent,
  whose entries must carry the inode number that the attributes report).
- The cache is kept over an update from v0.3 on (russ, 2026-12-25), so the
  schema steps stay, and step 3, which was written for a cache that an update
  clears, needs a schema step or a rule for the rows that have an old node
  id. That is not designed yet.
- xfs hands out the handle type 0x81 on a default mount.

## Recommendation

Build A in five landable steps (section 2). Node id of a new row on ext4,
xfs and btrfs: `2^62 + inode number`; generation: the backing's. Every
other backing keeps today's row id and random generation, through the same
table and the same code, differing in two lines of `InsertNewRow` and in
one rule: a node id with no row is rebuilt from the backing only when it is
in the derived range (no second design).

## 1. The kernel facts A rests on

Read in Linux v6.12, v6.18 and v7.3. The tests of phase 14.12 hold those
that a kernel could change; the numbers are used below.

1. ext4 accepts generation 0 in a handle as "any"
   (`fs/ext4/super.c:ext4_nfs_get_inode`): a code comment, not a promise.
2. So does btrfs (`fs/btrfs/export.c:btrfs_get_dentry`): kernel-doc.
3. xfs needs the exact generation (`fs/xfs/xfs_export.c:xfs_nfs_get_inode`).
4. xfs's `XFS_IOC_FSBULKSTAT_SINGLE` gives the generation of one inode
   (`fs/xfs/xfs_itable.c:xfs_bulkstat_one_int`) to a caller with
   CAP_SYS_ADMIN. A freed inode, or one being inactivated, is an error, never
   the next inode; one that is unlinked and still open answers with a link
   count of 0. On an idmapped mount it is EINVAL, so a SOURCE on one has no
   way to xfs's generation.
5. FUSE's generation is 64 bits on the wire and 32 bits in the kernel
   (`fs/fuse/inode.c:fuse_iget`, `inode->i_generation`).
6. A FUSE handle is the node id (64 bits) and the generation (32), and making
   one sends no request (`fs/fuse/inode.c:fuse_encode_fh`).
7. A handle whose inode the kernel does not hold brings `LOOKUP(id, ".")`
   (`fs/fuse/inode.c:fuse_get_dentry`), with export support only; a
   directory's parent `LOOKUP(id, "..")` (`fuse_get_parent`).
8. No other request names a node id that the kernel has not looked up:
   `fs/fuse/dir.c:fuse_lookup_name` has three callers, and every other
   request takes the id of an inode in memory.

Tests that run natively on 6.12, 6.18 and 7.3 (the QEMU guests, one test
binary each, `kernel_facts_*` style): (T1) per filesystem, take
`name_to_handle_at` of a live file, change the generation word to 0 and to
a wrong value: ext4 and btrfs open the first and answer ESTALE to the
second; xfs answers ESTALE to both; also that the decoded (ino, generation)
equal `statx` and `FS_IOC_GETVERSION`, and the handle types (the
no-uapi-copies rule). (T2) xfs bulkstat single, as root: live file equals
the handle's generation; unlinked but open: success, nlink 0, same
generation; unlinked and closed after a sync: an error that is not
success, never another inode; as non-root: EPERM; on an idmapped mount:
the error dcfs must handle. (T3) a FUSE test server replies generation
`2^32 + 5`: the handle's word is 5 and a later lookup replying 5 is not
stale; and that the reply to `LOOKUP(".")` with another node id gives EIO,
with another generation ESTALE, with ENOENT ESTALE. (T4) forget the inode
(drop caches or a fresh mount) and `open_by_handle_at` a file and a
directory: the server sees exactly `LOOKUP(id, ".")`, and for a directory
reconnecting also `LOOKUP(dir, "..")` up to the root, nothing else. (T5) a
request log over the existing guest workloads: every node id in a request
was in an earlier reply, apart from those two lookups. If T1 fails on a
future kernel, dcfs has the other way for ext4: the generation in the node
id's upper half (ino is 32 bits).

## 2. The design in steps

1. **Facts**: T1 to T5 above; no dcfs change.
2. **Codec** (`dcfs/handle_identity.{h,cc}`, Phase 14.2): from the handle
   bytes of ext4, xfs and btrfs to (ino, generation); from (ino, generation)
   to a handle; xfs bulkstat. btrfs: the handle also holds
   `root_objectid`; an instance serves one subvolume (the others are
   stubs), so it is a constant read at the start from SOURCE's root handle.
   Unit tests; no behaviour change.
3. **The form and the new rows**: node id `2^62 + ino`, `fuse_gen` = the
   backing's generation, for the three types; `kSchemaVersion` goes up so
   that the cache starts cold. The range is free: row ids are far below
   2^62, stubs are at 2^63 and up, the placeholders at 2^63 + 2^62 and up;
   `RefuseReservedIno` moves from 2^63 to 2^62. Nothing in the range clashes
   with the root (1) or with ext4's root (inode 2: SOURCE's root is always
   node id 1; the number 2 would only be asked for by a forged handle, and
   a derived id equal to the SOURCE root's number is answered ESTALE).
   Why not the bare inode number? Nothing in the table clashes with it
   (the root is 1, inode 1 is refused as Phase 14 says, the SOURCE root's
   own number is answered ESTALE) and it is simpler by one constant. The
   tag has one reason: a handle that v0.3.0 gave out, (row id, random
   generation), would otherwise be read as (inode number, generation) and
   would reach another object with probability 2^-32 (the README promises
   it never does). With the tag it is ESTALE every time, and a future change
   of meaning takes another tag value. Owner's choice; I recommend the tag.
4. **A node id with no row** (the point of the work): in `RequireAttr` (or
   the one place that finds a row), a miss for a node id in the derived
   range rebuilds the row: handle from the codec, `open_by_handle_at`,
   statx, upsert (`UpsertInode` already does the last two). Which
   requests: only `LOOKUP(id, ".")` and `LOOKUP(id, "..")` can arrive for a
   node id the kernel does not hold (fact 8). For a node id the kernel holds
   (every other request) the row goes only by dcfs's own choice (the places
   `ForgetStale`, `ForgetBelow`, `UpsertInode`'s stale rows, `RetireRemoved`
   drop it), and those keep their ESTALE. But A creates one hazard that
   the counter never had: a node id is reused when an inode number is.
   `lookups_` (the kernel's lookup counts) must therefore also hold the
   generation that was replied, and any request on a held node id whose row
   is missing, or whose backing object has another generation, answers ESTALE.
   (Phase 14's own finding of 2026-10-08 says the same.) A `LOOKUP(".")`
   rebuild gets its generation from the codec or bulkstat, replies it, and
   the kernel compares it with the handle's.
5. **Remove, rewrite**: the model's `Target` switch (flip it, delete the
   "today" branch), the `ident_target_*` cases made default, the docs and
   the README limits (a power loss and a wipe no longer end handles of the
   three types), the inverted `db-wipe` guest tests (they come first, as
   test-first, in step 4).

Cases: **reused inode numbers**: the backing gives the new object a new
generation (ext4 random; xfs one more than before; btrfs a new transaction
number); an old handle gets ESTALE except at 2^-32 (ext4), the backing's own.
While the kernel holds the node, dcfs keeps its fd of a removed object
(`RemovedIdentities`), so the number is not reused; the generation in
`lookups_` covers the rest. **Hard links** share an inode number, so one node
id and one row, as now. **O_TMPFILE and removed but held**: derived the same;
ext4 opens a handle of an inode with no links but a mode
(`fs/ext4/inode.c:__ext4_iget`), xfs bulkstat answers nlink 0: as the backing.
`RemovedIdentities` stays (it pins the fd). **btrfs**: stubs stay at 2^63 plus
tree id; a placeholder (a refused snapshot name, no backing inode) cannot be
derived and keeps counter and random generation, like the types of section 5.
**SOURCE moved or restored**: a block-level copy keeps UUID and handles, and
so do the derived ids, as the backing's do; a file-level restore gives new
inode numbers and generations, and the handles go ESTALE as on the backing.
**statfs, st_ino, st_dev**: unchanged; `st_ino` is already the backing's
number, `st_dev` the mount's, STATFS the backing's.

**Phase 14's file**: still right: the decoders and their layouts (14.2), the
generation from the handle for every file type, xfs via bulkstat, the
reserved-range refusal (built), the 2026-10-08 finding on held node ids,
stubs derived (built, `last_stub_id` gone), 14.1's test ideas. Made obsolete:
decision 1 (refusing unknown types: the generic path and NFS exist now),
decision 3 (no migration, delete `Migrate`'s paths: replaced by the schema
steps),
14.3's "`inodes.id` = backing ino, no AUTOINCREMENT" (the counter stays for
the other backings), 14.9's epoch and handle corpus (the cache clear and the
tag settle it; a corpus of released handles has no use when the cache is
never kept), the stub addendum (done), the test names `handles.sh` and
`nfs.sh` (shell; port to C++, rule 25.34; not checked what the current ones
are called).

## 3. What goes

Nothing of the schema steps, as the cache is kept over an update. The
model's "today" branch, the reuse analysis in the documents for the three
types, and the README's limits on handles go with step 5.

## 4. What only a row holds, and what a program notices after a clear

(Clean stop, then a cold cache; a crash is not the case.) Changed answers:

- **Access times of directories and symlinks**: dcfs's own, never written to
  the backing, kept in `inodes.atime_*`. After a clear the backing's older
  time returns: a program sees an atime go backwards. A real difference
  from the backing; the one a program can see.
- **Untold write errors** (`dirty.untold`, `needs`): the next `fsync` of
  that file returns 0 where it would have returned the error. The backing's
  own report does not survive a reboot either; not checked: a program that
  holds the file across a lazy unmount.
- **Held files** (`held_mounts`, `held_inodes`, the written hold): a program
  that kept a file open on the old mount, which writes it with no request,
  leaves the new cache stale about that file (README already says to restart
  such programs).
- **NFS handles**: every handle of v0.3.0 and every placeholder stub.
  Open files on a client fail `ESTALE`, or `EBADF` after its failed recovery.
- **Dirty marks**: after a clean stop only a recovery aid; the fresh cache
  owes one sync at its start (`sync_owed`): one backing sync, a spin-up
  possibly.

Cold only (slow, no changed answer): attributes, xattrs and their
completeness, symlink targets, dentry states (present, absent, unknown,
refused), `children_complete`, subvolume attributes. `cache_state`
(clean flag, mount id, boot id, source identity) is rebuilt. `kept_rows`
and `removing_only_link` serve only a crash's recovery. The in-memory
`removed_`, `pins_`, `lookups_` are gone at any stop. What else I did not
check: the `statx` birth-time and attribute columns for any later use.

## 5. Backings where it cannot be done

NFS client (the server's handle is up to 128 bytes, `fs/nfs/export.c`,
`NFS_MAXFHSIZE`, not rebuildable from a number), tmpfs (the generation is
random and no ioctl gives it; `mm/shmem.c`), unknown types: the smallest
thing is the row id and random generation that exist today, selected by a
per-type answer of `BackingFilesystem` (it already has the sync scheme and
`has_generations`): `InsertNewRow` takes the id and generation from the
type, and the rowless rebuild runs only for a node id in the derived range;
for the rest a node id with no row is ESTALE as now. That is one table, one
`InsertNewRow`, one `RequireAttr`; what stays that A would otherwise delete
is the counter, the random draw and the reuse analysis for those types. If
the owner would refuse those backings the second path goes entirely; that
contradicts the README, which vets tmpfs, and F1628, which plans NFS. For
those types the requirement is met up to a power loss only if B (a durable
row before the node id is replied) is added; it is not recommended in this
step.
