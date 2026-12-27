# Phase 14 — Identity from the backing filesystem

**Problem.** dcfs's FUSE nodeid is its own row id and its generation is a
random number stored in the cache DB, so NFS handles do not survive deleting
the DB, and identity needs durability machinery (random generations,
reuse-after-rollback analysis). Since history.md amendment 12 there is exactly one
backing filesystem, so backing inode numbers are unique and can be the
nodeids, as libfuse_passthrough does. The kernel already rejects stale
handles: after `LOOKUP(nodeid, ".")` it compares the reply's generation with
the handle's (`fuse_get_dentry`, fs/fuse/inode.c) and returns ESTALE on a
mismatch.

## 14.1 to 14.5: the design (2026-12-26, agreed with Product)

Read against `0685ace61`. It replaces the design, the decisions and the steps
of 2026-10-04, and settles what
`docs/plan/notes/node-ids-from-backing-2026-12-25.md` left open; that note's
recommendation stands. "New" marks what neither had.

**Goal.** A handle that an NFS client holds stays valid after the cache is
deleted, or after a power loss that rolls rows back, on ext4, xfs and btrfs.

### 1. Where it stands

- The kernel facts (T1 to T4) are on main: `kernel_facts_handle_bytes_test`,
  `kernel_facts_xfs_bulkstat_test`, `kernel_facts_fuse_handles_test`.
- `<xfs/xfs_fs.h>` is in the build (`@xfsprogs//:xfs_fs_header`), so nothing
  is needed in MODULE.bazel. It is LGPL-2.1, used as
  `docs/rules/licenses/lgpl-header-layouts.md` says, which
  `//tools/licence_use:tree_test` checks. `//dcfs:xfs_generation` is
  `testonly` until 14.4 needs it.
- All of it is built (14.1 to 14.5, 2026-12-27); section 11 has what differs
  from this text.

### 2. The identity

- Node id: `2^62 + inode number`. Generation: the one in the backing's handle,
  for every file type. (`inodes.backing_gen` will not do: it is 0 for symlinks
  and special files.) SOURCE's root stays node id 1, generation 0.
- For ext4, xfs and btrfs only, by a new answer of `BackingFilesystem`
  (`derives_node_ids`). NFS, tmpfs and every other type keep the row id and the
  random generation, through the same `InsertNewRow`.
- New: only those three refuse inode numbers from 2^62 up. The note moves
  `RefuseReservedIno`'s limit for all; an NFS server's file ids may use all 64
  bits, so for the others it stays at 2^63.

### 3. Only `LOOKUP(id, ".")` rebuilds a row (new: narrower than the note)

If the id is in the derived range and has no row: make the handle, open it,
read the real handle back from the descriptor, statx, `UpsertInode`, reply.
ext4 and btrfs take generation 0; xfs needs bulkstat first. The kernel
compares the generation replied with the client's.

- `LOOKUP(id, "..")` need not rebuild. The kernel sends it only for a directory
  it has just been given, whose row the `"."` made; `ParentOf` does the rest.
- `"."` rebuilds even if `lookups_` still counts the id: the kernel sends it
  only when it has no such inode in its table. If `removed_` holds the id, it
  is ESTALE, as now.
- Every other request on an id with no row stays ESTALE. The kernel sends no
  generation with those, so a rebuild could reach another object.
- `lookups_` also keeps the generation last replied; a request on a held id
  whose row has another is ESTALE.
- A derived id equal to the number of SOURCE's root is ESTALE.
- A row id from before the update is ESTALE without touching the disk.

### 4. SOURCE that is a directory inside its filesystem (new)

Today dcfs reaches by handle only what it has seen below SOURCE. A rebuild
reaches any inode number of the filesystem (of the subvolume, on btrfs).

- **Cache.** What is outside SOURCE changes without dcfs. So a rebuilt row
  of a file records no attributes until the cache has a name for it below
  SOURCE. This is the state that F3078 made for mountpoint names (`nlink` NULL,
  `JudgeRecord`). Where SOURCE is the filesystem's own root, rows are recorded
  at once.
- **Directory.** One open of `".."` tells which side of SOURCE it is on: the
  kernel answers ENOENT for a directory outside the mount dcfs serves, at any
  depth (F2 below). So the rebuild asks that first and answers ESTALE outside;
  a directory inside is recorded at once.
- **Access.** Nothing tells whether a *file* without a name is below SOURCE. A
  client that guesses an inode number and its generation reaches a file outside
  it. An export of a subdirectory straight from the disk has the same property
  (exports(5), `subtree_check`), but for dcfs it is new. Section 10 has the
  ruling.

### 5. State that is kept by id, now that an id can come back (new)

Row ids were never reused. A derived id returns when the filesystem reuses the
inode number. Dirty rows outlive their inode on purpose, and some sets in
memory are never cleaned. By reading, these go wrong:

| What | What a new object at the number would get |
|---|---|
| `dirty.needs` = 3 (failed) | no sync point ever syncs it: `kSqlInsertDirty` only raises `needs` |
| `dirty.untold`, `write_errors` | its first fsync reports the old file's error |
| `refused_deletes_` | its row is deleted by the retry |
| `mountpoints.outside` / `.below` | a directory is taken to be on the side its predecessor was on |

The same id also comes back for the **same** object: its row was dropped
(`ForgetStale`, `ForgetBelow`) and is read again, while its dirty row still
holds an untold error or the failed mark. That must be kept (Product,
2026-12-26). So the generation decides, and whatever is kept by id says which
generation it is of:

- `dirty` gets a column `fuse_gen`, filled by the schema step and by every
  insert. `write_errors`, `refused_deletes_` and `mountpoints.outside` and
  `.below` hold the generation beside the id.
- `InsertNewRow` under a derived id keeps what has the new row's generation. It
  drops the rest, and gives the dirty row the needs of a new object.

Why not retire the state when the object is known to be gone: a daemon that
dies between the backing's unlink and its record leaves the row and the mark
behind on the same boot, so every way in which an object is found gone would
have to retire them too. The generation is in the dirty row itself, so no crash
parts the two.

Two objects of one number with one generation: on ext4 by chance (2^-32), on
btrfs after a power loss that rolled a transaction back. In the second case the
start on another boot has already ended the failed mark and the untold error
(`kSqlRebootedNeeds`). In the first a file is told of an error it did not have,
and the failed mark keeps it out of the sync points; accepted, as ext4 itself
cannot tell the two handles apart.

Tests, failing first: the four lines of the table for another object, and "same
object, row dropped and read again: the error is still told". The rule goes
into the model with 14.3. Before 14.3, every other container keyed by
`InodeId` is checked again on the final code.

### 6. Caches that exist: renumber once, at the update (new)

An update keeps the cache (russ, 2026-12-25), so its rows need new ids.

**Recommended: one conversion in the schema step.** Every row of the three
types gets its derived id and generation, in the step's one transaction. No
kernel holds an id at a start, and v0.3.0's handles may end.

Not recommended: leaving old rows as they are. They would go on giving out
handles that die with the cache, for as long as the rows live.

- **Not SQL alone.** `SchemaStep` has only SQL, and SQL cannot tell ext4 from
  f2fs, whose handles look the same. The step needs `derives_node_ids` and the
  decoder, so `SchemaStep` gets a function beside its SQL.
- **Order.** `dentries`, `subvolumes`,
  `directories`, `symlinks`, `xattrs`, `held_inodes` and `dirty`, each through
  the old id; `inodes` last. Dirty rows without an inode stay as they are.
- **The version goes up** though no table changes: an older dcfs must refuse
  the converted cache. It comes after F3203's step.
- **Tried** on lane 107's schema with 20,000 made-up files (Python's SQLite
  3.45, a SQL function for the generation): names, listing order, generations,
  foreign keys and `integrity_check` all came out right.
- **Measured** (2026-12-26, made-up files in directories of 20, the same
  SQLite, a machine with a load of 50 to 130 on 8 CPUs, so the CPU time is what
  to compare):

  | Files | SQLite's cache | Foreign keys | CPU | Elapsed | Written |
  |---|---|---|---|---|---|
  | 1,000,000 | 2 MB, the default | on | 71 s | 469 s | 3.7 GB |
  | 3,000,000 | 2 MB, the default | on | 253 s | 1776 s | 12.5 GB |
  | 1,000,000 | 256 MB | on | 58 s | 115 s | 1.1 GB |
  | 1,000,000 | 256 MB | off | 33 s | 43 s | 1.1 GB |

  So the step runs with a larger cache and with foreign keys off, which has to
  be set before its transaction, and ends with `foreign_key_check` (its own
  time is not measured, nor are three million files this way). It happens once,
  so if it stays near the million's rate, a start of a minute or two for some
  millions of files does not change the choice. The write-ahead log grows to the
  size of the new database, 1.3 times the old one: the free space it needs goes
  into the README.
- **What the step keeps to** (Product, 2026-12-26). `PRAGMA foreign_keys` does
  nothing inside a transaction: it is set before the BEGIN, put back on every
  way out, a failure included, and read back. `foreign_key_check` runs before
  the commit; if it finds a row, the step rolls back and dcfs refuses to start,
  with the reason. A full disk leaves the old cache whole, and the message
  names the space needed; a test shows it. One line with the number of files is
  logged before the step, as the start waits for it.

### 7. xfs behind an idmapped mount (new)

Bulkstat answers EINVAL through an idmapped mount, so dcfs needs a descriptor
of the same filesystem without the mapping. By reading, two ways:

- `open_tree_attr` that clears the mapping: in v6.18, not in v6.12;
- `fsopen`, `fsconfig` with SOURCE's device, `fsmount`: gives a mount of the
  superblock that exists, on every kernel dcfs supports, if the read-only state
  is the same.

The second is what dcfs does. A kernel-fact test (F1 below) shows that such a
mount answers beside an idmapped one, as a detached copy that no namespace
shows, and that nothing holds the device once it is closed. The test mounts
with mount(2), at a path; 14.4 makes the mount detached from the start.

### 8. Steps

1. **Facts.** F1, the fresh mount of section 7:
   `kernel_facts_xfs_bulkstat_test`,
   `AnotherMountOfTheDeviceAnswersBesideAnIdmappedOne`. F2, the `".."` of a
   directory outside SOURCE: `kernel_facts_handle_bytes_test`,
   `ADirectoryOutsideABindMountHasNoParentOnIt`.
2. **14.1, failing tests, on the branch.** In C++ guests, on all three types: a
   file, a directory, a symlink, a FIFO and a file in a subdirectory opened by
   handle after the cache is deleted; an NFS client's open file across it; an
   inode number reused meanwhile is ESTALE; F3127's undone removal; SOURCE as a
   subdirectory. `db-wipe-estale` and `nfs-db-wipe-estale` are inverted.
3. **14.2, the codec.** `dcfs/handle_identity.{h,cc}`: handle to (inode number,
   generation) and back; xfs bulkstat. It takes xfs's short handle too
   (inode32). No behaviour changes, so it can land by itself.
4. **14.3, ids and the cache.** Sections 2, 5 and 6, with the model: set
   `Target = TRUE` in `formal/IdentTrace.cfg` and in every
   `formal/trace_tests/ident_*.cfg` variant; point `ident_nodeid_reused`,
   `ident_nodeid_reused_while_held`, `ident_nodeid_reused_twice` and
   `ident_generation_changed_after_forget` in `formal/BUILD.bazel` at the
   default cfg; drop `ident_nodeid_reused_today` and
   `trace_tests/ident_target.cfg`.
5. **14.4, requests.** Sections 3 and 4. `//dcfs:main` then depends on
   `//dcfs:xfs_generation`, which needs its row in
   `tools/release/components.txt`.
6. **14.5, cleanup.** The model's "today" branch, design.md, the README.

14.3 and 14.4 land together: a derived id without the rebuild gains nothing.
T5 (the request log) stays the condition for dropping the id table, which is
not part of this.

### 9. What is dropped from the phase file

Decision 1 (refuse unknown types), decision 3 (no migration), the bare inode
number as node id, 14.9's epoch (the 2^62 tag replaces it: a change of meaning
takes another tag), and the stub addendum (done).

14.9's handle corpus stays, as a later step: a handle that a released version
gave out reaches the same object in the current build, or is ESTALE. It starts
with the first release that has derived ids.

NFS as SOURCE: the README says its handles end with the cache.

### 10. Rulings

1. **SOURCE inside a filesystem**: a valid handle whose file has no known name
   is served, with a README line (Product, 2026-12-26: "behave like the
   backing" settles it; russ is told and may object).
2. **Which backings derive**: those whose object opens by its inode number and
   generation. For any other the cache may be the only place that holds the
   handles (russ, 2026-12-26: "For a tmpfs source the cache can be the source of
   truth for handles too. In general any backing that the handle cannot fit in
   the inode + generation is acceptable."). The README says so once, for tmpfs,
   NFS and the rest. A type whose format dcfs has no test for (f2fs, say) also
   keeps the row id until it has one.

### 11. As built (2026-12-27)

- **Generations beside an id.** A trigger notes the generation in
  `dirty.fuse_gen` when the row goes, and another drops the dirty row when a row
  of another generation comes. `write_errors` holds none of its own:
  `StartClean` clears it. `mountpoints.outside` and `.below` are dropped at
  every insert.
- **`lookups_`** keeps no generation. `Context::held_generations` has it for the
  held node ids whose row went, and for no other.
- **The model** keeps both identities, as both exist. The trace says of each
  node id which kind it is (`"derived":true`), so no configuration was flipped.
- **The conversion** changes 10,000 rows with one statement. Measured with
  3,150,001 objects in a database of 0.7 GB, on a machine that did little else:

  | Inode numbers | Rows at once | Elapsed | Memory | Log | Written |
  |---|---|---|---|---|---|
  | in the order of the rows | 10,000 | 20.9 s | | | |
  | random | 10,000 | 96.8 s | 395 MiB | 837 MiB | 2.5 GB |
  | random | all | 69.5 s | 926 MiB | | |

- **`cache_state.unnamed_rows`** is new: until a file has got its row from a
  handle where SOURCE is inside its filesystem, no request asks whether its file
  has a name.
- **The root of the filesystem** is known by its number on ext4 and btrfs, and
  asked of xfs.
- **The mount without the mapping** for an idmapped xfs SOURCE is kept once
  made.

## Finding from the identity model (12.5, 2026-10-08)

Under out-of-band inode recycling, a nodeid the kernel still holds whose
row went (14.2 resolves uncached nodeids by inode number) would be
reopened by inode number and reach the NEW object: worse than "out-of-band
recycling unsupported" suggests. In mainline FUSE only entry replies and
handle decoding (`fuse_get_dentry` → LOOKUP(".")) make the kernel compare
generations; a GETATTR/OPEN/READ on a held inode carries none. So 14.4
must, for a nodeid held in this mount without a row, reopen with (or
compare against) the generation it handed out in this mount, else answer
ESTALE. The identity model's `IdentTrace.tla`: `T_IdReply` keeps today's
AUTOINCREMENT rule ("no reply after the row went") under the default cfg
(`Target = FALSE`) and, with `Target = TRUE` (`trace_tests/ident_target.cfg`),
lets a nodeid come back once its row went and the kernel holds none, with any
generation; 14.3's entry says what to flip with the schema change.

## Decision: no filesystem-UUID requirement, handles stay (russ, 2026-10-08)

Context: dcfs refuses a source without a filesystem UUID (FUSE mounts,
tmpfs, NFS clients; `FS_IOC_GETFSUUID` is UNIMPLEMENTED there), which 8.4
hit when it tried a dcfs-over-dcfs test.
- dcfs keeps reaching objects **only by handle** (`name_to_handle_at` /
  `open_by_handle_at`); a handle-free access path is a large complexity
  increase and is not wanted. A backing whose root cannot give a handle is
  refused at start with a message saying so (FUSE filesystems without
  export support stay unsupported; NFS clients and tmpfs, which export
  handles, become possible).
- Tying the cache to the backing by UUID is not required: if the operator
  mounts a different filesystem under dcfs, that is garbage in, garbage
  out. No new identity marker (no xattr or file written into the backing).
  Use the filesystem UUID when the backing has one (as today); when
  `FS_IOC_GETFSUUID` is unsupported, fall back to something cheap and
  always available, the mount point (the source spec as written) plus
  `statfs` `f_fsid`, recorded in `cache_state` and compared at start as a
  sanity check with a clear error, never as a guarantee (russ, 2026-10-08:
  "use the uuid if it is available").
  One abstraction over the two (a `SourceIdentity` value built once at
  start from whichever source is available, compared and printed through
  one interface); the rest of the code never branches on "UUID or
  fallback" (russ, 2026-10-08; style rule 25.5).
- The NFS export side (handle classes, generation, `ident.tla` from 12.5)
  is unchanged by this; it keys on the backing's handles, not the UUID.


## 14.9 The NFS handle is a compatibility surface: a nodeid epoch and a handle corpus (russ, 2026-10-11)

**Superseded in part (2026-12-26):** section 9 of the design above says what
remains of this: the corpus, as a later step.

russ, after the trial: "Node IDs already is something that requires
backwards compatibility, or at least robust detection if the NFS server
asks for a node ID generated in a dcfs version that's no longer
compatible." The kernel's FUSE export operations put dcfs's nodeid and
generation into every NFS file handle; those handles live on clients
across server reboots and dcfs upgrades, and knfsd asks dcfs about them
without a LOOKUP first. Once 14.3 is built (it is not yet: see the design
above), the nodeid is the backing inode
number and the generation the backing inode's generation (0 where the
filesystem has none; stubs take nodeids above a high-water mark), so a
handle will survive a cache wipe and a reboot by construction, and
what would remain undetected is (a) a generation-0 filesystem recycling an
inode number, (b) a stub nodeid reassigned after a wipe, and (c) a dcfs
version that changes what either field means.
1. **An epoch that makes the past unresolvable.** The fields are the
   kernel's: 64-bit nodeid, 32-bit generation. Where to carry a
   per-database epoch (stored in `cache_state`, bumped by a wipe or by a
   migration that reinterprets either field) is a measurement first:
   ext4 inode numbers are 32-bit, xfs and btrfs use up to 64, so the
   nodeid's high bits are free only where the backing says so; the
   generation's bits are the alternative for generation-0 filesystems and
   stubs. The requirement is the fixed point: a handle minted under
   another epoch answers ESTALE deterministically, never another object.
   The root nodeid (FUSE_ROOT_ID = 1) is the one constant.
2. **The rule, from the first release**: the meaning of (nodeid,
   generation) is a public interface. A change to it bumps the epoch; a
   handle from an unknown epoch is ESTALE; the README's NFS section says
   so; the identity model (12.5) gains the epoch.
3. **A handle corpus test**: for each released version (starting with the
   first), a fixture holding handles it minted for a known tree (nodeid,
   generation, backing identity); the current build must resolve each to
   the same object or answer ESTALE, never another object. Generated by a
   Bazel target from the pinned previous release's binary when there is
   one; until then the fixture is the current build's own, so the
   mechanism exists on day one.
4. The reboot shape is the one that matters (russ: "the most important
   thing that they survive is a server reboot"): 15.12's test becomes a
   systemd-guest reboot with an NFS export of a dcfs fstab mount and a
   client holding handles and an open file, mount and export restored by
   fstab, the client's handles resolving afterwards; the daemon-restart
   and bind-export cases are the smaller variants.
Owner: dcfs-protocol (identity). After the Queue's items 3-5; before the
first release in any case. Related: keeping the /dev/fuse descriptor
across restarts (notes/trial-2026-10-11.md) is demoted to "probably
never" (russ: the in-process state handed between versions would be a
second compatibility surface on top of the database's; the reboot case
is what matters and this design does nothing for it).

Addendum (russ, 2026-10-11, on stubs: "Why can't we use the underlying
filesystem's inode+generation? I know it's hidden, but there's a way to
access it anyway, right?"). Today a stub's nodeid is a counter from 2^63
(`cache_state.last_stub_id`), never reused, which is bookkeeping that
exists only because the stub's identity was not derived from the
backing. A derivation exists for both kinds of boundary:
- A real mount: the covered directory is an inode of the backing
  filesystem, unique in our nodeid space, and its inode number is
  already in dcfs's hands: the parent's `getdents` returns the directory
  entry's own `d_ino`, not the mounted root's. Its generation and handle
  are reachable only by opening it, which path lookup will not do (it
  follows the mount); a private copy of the mount namespace with the
  submount detached would, at a cost per probe. So: nodeid = 2^63 |
  covered d_ino, generation 0 (the generation-0 rules apply).
- A btrfs subvolume: there is no covered inode (the dentry is the
  subvolume's root, ino 256 in its own tree, so `d_ino` collides across
  subvolumes), but the subvolume id (BTRFS_IOC_GET_SUBVOL_INFO on the
  root, which is openable; dcfs refuses its contents by policy, not for
  lack of access) is unique in the filesystem and never reused. So:
  nodeid = 2^63 | subvolume id, generation 0.
Both are stable across cache wipes and reboots, need no counter and no
"never handed out again" rule, and keep the reserved range's property
that no regular object collides. Semantics match: a boundary at a
directory keeps its identity whatever is mounted there; a subvolume
deleted and recreated under the same name is a new object. To settle in
14.9 together with the epoch (the stub range is the high bit the epoch
cannot have; the generation carries it for stubs as for generation-0
files). Cost: a schema change to `stubs` (no migration before release).
russ, same day: "When you start investigating replacing the stub files,
do more in-depth investigation, and maybe a little prototyping. I'm not
convinced yet that this is a good idea, nor that it will work." So this
is an investigation with a prototype before it is a design: in a guest,
measure what `getdents` actually returns as `d_ino` for a covered
directory on ext4, xfs and btrfs (and for a bind mount, an overmount of
the same directory, an autofs point, an NFS submount); what
`BTRFS_IOC_GET_SUBVOL_INFO` returns for a subvolume reached through
dcfs's O_PATH descriptors and whether the id is stable across snapshot,
rename and send/receive; how a stub's nodeid behaves across a cache
wipe, a reboot and a dcfs upgrade in the identity model (12.5) with the
derivation substituted; whether the generation-0 rules give the ESTALE
semantics the NFS handle needs; and the per-probe cost if the covered
directory's handle is wanted (a private mount namespace, measured). A
small prototype on a branch (the derivation in `cache::SetRefused`, the
existing stub tests, the identity oracle after a crash) and a written
comparison with the counter before any decision; the decision is
russ's.

## 14.10 Identity for backing filesystems without a UUID (network filesystems first) (russ, 2026-10-16)

The review of 15.11 found that NFS has never worked as a backing:
`GetDeviceId` (dcfs/device_id.cc) refuses any filesystem whose
FS_IOC_GETFSUUID answers ENOTTY, and NFS never sets a superblock UUID. russ
wants network backings supported for administrators who can guarantee
exclusive access, so this is a design step, protocol agent, after the
current queue. Questions to settle, with the identity model (12.5) updated
in the same change: what identifies the backing across mounts and reboots
when the kernel offers no UUID (for NFS: the server, the export path and
the filesystem id NFS reports in statfs/fsid and in its file handles; for
SMB/CIFS: server and share; an administrator-supplied identity in the
mount options as the general fallback, with the cache refusing a mismatch);
whether file handles (`name_to_handle_at`) are stable enough on the network
filesystem to key rows by (NFS handles are; check what the client returns
and whether open_by_handle_at works on an NFS client mount); what happens
when the server restarts or the export moves (stale handles: ESTALE
handling and the identity oracle); what the generation-0 rules give where
the filesystem reports no generation. Deliverables: the design in
docs/design.md, the identity model change and its known-bug variants, a
QEMU guest test with an in-guest NFS server as the backing (the nfs test
already runs knfsd), README's network-backing example restored as
supported, and the systemd guest's `_netdev` line backed by a real NFS
mount. Until then README marks network backings unsupported (15.11c).

**Design half done (2026-10-17, lane-4, dcfs-protocol).** Split: 14.10 is
the evidence, the design and the model; the code, the dcfs guest tests and
the README go to 14.10b below. What was settled:
- Evidence: `//test/qemu:nfs_backing_test` (no dcfs; the guest's knfsd
  exporting ext4, a loopback NFSv4.2 client) pins what the design rests on:
  FS_IOC_GETFSUUID `ENOTTY`, `f_fsid` 0, `st_dev` per client superblock
  (shared by mounts of one server filesystem, whose mountinfo source is the
  first mount's), handles = fileid + type + the server's handle (which
  carries the server's inode number and generation), `open_by_handle_at`
  works, FS_IOC_GETVERSION `ENOTTY`, the server's birth time, a recycled
  inode `ESTALE`, a server restart invisible (byte-identical handles, a held
  descriptor reads on), an export moved with the same fsid invisible, a new
  fsid `ESTALE` for everything including the mount's root, one fsid number
  on two filesystems giving identical root handles.
- SMB/CIFS cannot be a backing whatever its identity: no export operations
  (`CONFIG_CIFS_NFSD_EXPORT` depends on `BROKEN`, and has no `fh_to_dentry`),
  so no `open_by_handle_at`, and dcfs reaches objects only by handle. Not a
  follow-up for identity; it would need the handle-free access path russ
  rejected on 2026-10-08. No samba or ksmbd-tools in the guests either.
- The design: docs/design.md "Backings without a filesystem UUID (network
  filesystems)": `SourceIdentity` (a UUID, or only `f_type` for an NFS
  client), with the root row's handle check as what tells two exports
  apart, `f_fsid` dropped from 2026-10-08's plan (it is 0), the
  administrator's guarantees (exclusive access, a fsid unique across every
  server and fixed, no replacement while dcfs runs; neither a hard mount
  nor a sync export is required) and two server requirements (handles
  change when an inode number is reused, `no_root_squash`), the handle and
  generation rules (today's matching unchanged; Phase 14 needs a digest
  generation and no open by number on NFS), and what the cache does on a
  server restart, an outage (with the parent check's unsoundness on NFS
  that 14.10b item 4 fixes), a changed fsid, a moved export and volatile
  handles.
- The model: ident.tla gains `Swap`/`StartRefused`, `ServerDown`/`ServerUp`
  with `VolatileHandles` and `TransientEstale`, the parent check as
  `Confirmed`, and `OpenByIno`; `MC_ident_net.cfg`,
  `MC_ident_target_net.cfg`, three known bugs (`ident_net_no_source_check`,
  `ident_net_forget_on_error`, `ident_net_unconfirmed_estale`) and four
  limitations (formal/README.md).
- The Opus review of 2026-10-17 (H1, H2, M1-M5, L1-L6) is folded into the
  design, the model, the probe and the brief below.
- russ's rulings (2026-10-17): a soft mount is neither refused nor
  recommended against (its timeout is a backing `EIO`, which the tri-state
  protocol already handles), and README says nothing about hard or soft; a
  sync export is not required, and README says instead that after a server
  crash with an `async` export the cache may list changes the server lost,
  so the administrator probably wants to delete the cache database; Phase
  14's generation on NFS is a digest of the server's handle bytes (for
  Phase 14's own steps, not 14.10b); no backing name at all (neither a
  `dcfs.backing_id` option nor the mountinfo source): the identity of a
  backing without a UUID is `f_type` plus the root row's check, and README
  requires a unique, fixed fsid per export (as exports(5) does), which also
  gives persistent handles. Two filesystems under one fsid number are a
  documented limitation (`limitations/ident_net_same_identity`), not a
  guarded case.
- russ confirmed the three guarantees (2026-10-17): exclusive access; a
  unique, fixed fsid per export; and no replacement (replica swap) while
  dcfs runs, documented as NFS failover to a replica being not recommended,
  with why (README's wording in 14.10b's Docs below). The design is final.

## 14.10b Network backings: the implementation

Moved from M3 to M4 (russ, 2026-10-19: "Network backings can move to M4.").

Owner: dcfs-protocol. After the error-handling rework of dcfs/ that was in
flight on 2026-10-16 (it touches device_id.cc and main.cc). Test first
throughout; the design is docs/design.md "Backings without a filesystem
UUID", final as of 2026-10-17. russ's rulings of that day are in the
brief: no backing name, no hard-mount or sync-export requirement, and the
three guarantees below.

Code:
1. `SourceIdentity` (dcfs/device_id.{h,cc}, renamed or not) replaces
   `DeviceId` as the source's identity, one type with one interface
   (russ, 2026-10-08; style 25.5): a UUID with btrfs's subvolume id, or
   only `f_type` for an NFS client. `Serialize`/`Parse` become
   variable-length with a kind byte; `ToString` prints the filesystem type
   by name (`FstypeName`). `GetDeviceId`'s `ENOTTY` branch builds the
   `f_type` kind **only for `NFS_SUPER_MAGIC`**; every other filesystem
   without a UUID stays `Unimplemented` at start (review H2: jfs and ntfs3
   have export operations but no UUID and a root handle that is the same
   on every instance; OpenZFS has handles too). Decide in the step whether
   `FileHandle` and the `filesystems` table keep a per-handle device at all
   (one backing per database since amendment 12; the schema may change
   without a migration before release): one way to do it, and the report
   says which.
1b. (review M5) Every place that reads `DeviceId` equality as "the same
   filesystem" stops doing so, since two NFS filesystems (a crossmnt child
   the client automounts, or a second export) share the `f_type` identity:
   - `FileHandle::FromDirEntry` (file_handle.cc): after a mount-id change
     it calls `GetDeviceId` on the entry and tags the handle with it; on
     NFS that is the source's identity again, so a child filesystem's
     handle would be opened against the source's mount fd. The mount-id
     change itself (as `IsBoundary` uses it) must decide "another
     filesystem": refuse or treat as a boundary, never tag with the
     source's identity.
   - `MountFds` (mount_fds.h), keyed by `DeviceId`: holds only the source
     since amendment 12; a second key equal to the source's must be
     impossible (a RET_CHECK naming the invariant), or the map goes.
   - the `filesystems` table and `PurgeFilesystem` (metadata_cache.cc,
     backing.cc's start-time purge of submount rows): a row whose device
     equals the source's but is not the source must not exist; say what
     the purge does with one (it would purge the source).
   The step lists every other `DeviceId ==` or `MountFds::Get` it finds and
   what each does.
2. The start compares the stored identity with the current one in main.cc's
   existing check and refuses a mismatch naming both and the remedy (delete
   the database). The root row's check stays as it is; for a backing
   without a UUID it is what tells two exports apart, and its message says
   so (an export re-made with another fsid, or another export).
3. `name_to_handle_at` of SOURCE failing with `EOVERFLOW` at start gets an
   error naming the server's handle size as the cause.
4. (review H1) The parent check made sound for NFS. Today
   `StaleOrUnreadable` (backing.cc) takes a parent's `ESTALE` from
   `OpenNode` as "that directory is gone" and skips the name; on an NFS
   client a parent's `open_by_handle_at` can succeed from the client's
   inode cache while `VerifyBackingIdentity`'s statx gets a transient
   `ESTALE`, which `OpenNode` passes up unconfirmed, so an object at depth
   two or more is forgotten although it exists. The fix: a parent's
   `ESTALE` counts as gone only if the parent's own row was confirmed gone
   (its own `StaleOrUnreadable` said so and `ForgetStale` ran, which the
   caller can see: the parent's row is absent afterwards); any other
   `ESTALE` from the parent is a name that cannot be checked (`EIO`, row
   kept). An alternative with the same effect: route the identity statx's
   `ESTALE` through `StaleOrUnreadable` too, so `OpenNode` never returns an
   unconfirmed `ESTALE`. One of the two, and the report says which and why.
   Nothing looks at hard or soft mounts (russ, 2026-10-17): an `EIO` or
   `ETIMEDOUT` from a soft mount's timeout is a backing error like any
   other.

Tests (failing first; the guests chrooted into the Debian rootfs with the
guest's own knfsd, as nfs_backing_test sets it up):
- Unit: `SourceIdentity` round trips, comparison and printing of both
  kinds; device_id_fault_test's `NfsIsRefusedBecauseItHasNoFilesystemUuid`
  becomes the `f_type` case; a fault test that a non-NFS filesystem whose
  `FS_IOC_GETFSUUID` answers `ENOTTY` (the fault layer's `fstatfs_type`
  set to jfs's magic, say) is still refused with `Unimplemented`; a
  database made on one `f_type` refused on another; the `EOVERFLOW`
  refusal; the parent check's new rule (a parent whose `OpenNode` answers
  an unconfirmed `ESTALE` makes the child `EIO`, row kept; a parent
  confirmed gone forgets the child), with a fake for the parent's open.
- The transient-`ESTALE` window in the guest, opened deterministically (no
  timers): export with knfsd's `mountpoint` option and unmount the
  exported filesystem under it (or have nfsd serve before `exportfs`
  loads the export), mount the client with `actimeo=0` so the client asks
  the server, and touch an object at depth two whose parent's client inode
  is cached; the request gets `EIO`, no row is forgotten (`testutil sql`),
  and after the export is back the object is served again. Then the same
  for a file dcfs holds a descriptor on: what the stale client inode does
  to the held descriptor and to a passthrough file, measured and written
  into design.md.
- A guest test of dcfs on a loopback NFS mount of ext4: listing and content
  match the export; a warm metadata pass makes no NFS round trip (the
  client's `/proc/self/mountstats` GETATTR/LOOKUP counts unchanged) and
  reads nothing on the server's disk; write-through lands on the server; a
  dcfs restart keeps rows and FUSE handles; a file recycled on the server
  between dcfs runs leaves dcfs's old FUSE handle `ESTALE`.
- The same guest: a server restart while dcfs runs (hard mount) resumes,
  a held descriptor reads on, no row is forgotten (`testutil sql` row
  counts before and after) and no request gets `ESTALE`; the same outage on
  a soft mount (a short `timeo`): requests that reach the backing during it
  fail with `EIO` or `ETIMEDOUT`, a mutation's records are unknown and
  re-probed after it, no row is forgotten, and everything is served again
  once the server is back; the export's fsid
  changed while dcfs runs: requests fail, no row is forgotten, and after
  remounting the export and restarting dcfs the start refuses with the
  identity message; deleting the database starts cold.
- Identity at start: the export moved to another path with the same fsid
  starts warm; vdb re-exported under another fsid is refused (root handle);
  vdc exported under a UUID fsid in vdb's place is refused (root handle);
  vdc exported under vdb's fsid number is not detected, the documented
  limitation, which the test pins so that a change in it is seen (and
  README's unique-fsid requirement names).
- The systemd guest's `_netdev` line on a real NFS mount: the Debian cloud
  image (third_party/debian_cloud) has no NFS server; either add
  nfs-kernel-server to that guest's image or export from a second guest, the
  cheaper one measured first. Assert that the NFS line and the dcfs line on
  it mount at boot in order after the network, and unmount before it.
- formal: nothing new expected (the model has the swap, the outage with a
  transient `ESTALE`, the confirmed-only forgetting and the refusal); if
  the code's start check emits a trace event, IdentTrace validates it.
- (review M4) Every behavioural assertion above fails today for the wrong
  reason (dcfs refuses NFS at start), so each one gets a mutation of the
  new code shown to fail it, quoted in the report: forgetting a row on
  `EIO` (`forget-on-eio`), taking a parent's unconfirmed `ESTALE` as gone
  (today's code), skipping the start's root check, building the `f_type`
  identity for every `ENOTTY` filesystem, and tagging a mount-id-changed
  entry with the source's identity.

Docs: README's network-backing paragraph and fstab example restored as
supported, with exactly these three guarantees (russ, 2026-10-17):
- exclusive access: nothing but dcfs changes the exported tree, on the
  server or from another client;
- a unique, fixed fsid per export, unique across every server this cache
  database is ever used with (two servers that both export `fsid=1` look
  the same to dcfs; exports(5) asks for a unique fsid per server);
- no replacement while dcfs runs, in these words (russ, 2026-10-17): "NFS
  failover to a replica under a running dcfs is not recommended. The
  replica answers with the same address, filesystem id and, for a
  block-level copy, the same file handles, so dcfs cannot tell that the
  server changed; and a replica can lag the primary, so dcfs would go on
  serving metadata for changes the new server never received. If the
  exported filesystem is replaced by another copy of it, for example on
  failover to a replica, stop dcfs and delete the cache database before
  using it again.";

two requirements on the server (review M2, M3; russ sees them as README
requirements):
- the server's file handle changes when an inode number is reused (knfsd
  over ext4, xfs and btrfs does: the generation is in the handle);
- the export has `no_root_squash` (dcfs reaches and probes objects as
  root);

and the `async`-export note (after a server crash the cache may list
changes the server lost, so delete the cache database), and nothing about
hard or soft mounts; the Requirements list says what a backing without a
UUID needs (only NFS is accepted); design.md's section loses its "until
then" sentence and its "not sound on NFS yet" paragraph once item 4 lands.

## 14.11 Deterministic FUSE generations (russ, 2026-10-20; backlog)

Backlog after M3, low priority (russ, 2026-10-20: "queue it up late in the
project. It is not important, but I would like to explore it at some point.").
Not in any milestone. Owner
dcfs-protocol. The rationale is `docs/design.md` "Why random rather than a
counter" (around line 405).

Explore deterministic FUSE generations that cannot collide, replacing a random
generation per row.

- A durable run epoch is incremented in its own `synchronous=FULL`
  transaction and fsynced before the first lookup is answered. Every row made
  in that run carries it as, or within, its 32-bit generation.
- A rolled-back id can only be reissued in a later run, so an old (id, gen)
  handle is guaranteed ESTALE.
- A wiped database is covered by a random starting epoch at database creation,
  so there is one 2^-32 chance per rebuild instead of 2^-32 per reissued id.
- Benefits: deterministic in normal operation, and tests need no fixed seeds.

Order (TDD): model first in `formal/ident.tla`, then the code, then
`docs/design.md`.

## 14.12 Kernel facts for the node ids, and T5's place (Product, 2026-12-25)

Step 1 of the node-id design
([note](../notes/node-ids-from-backing-2026-12-25.md)) is on main as
the guest tests `kernel_facts_handle_bytes_test_*`,
`kernel_facts_xfs_bulkstat_test` and `kernel_facts_fuse_handles_test` (T1 to
T4, on 6.12, 6.18 and latest). T3 and T4 differ from the design: LOOKUP "."
answered with another node id (or another generation, or nothing) is ESTALE,
not EIO, because do_handle_to_path (fs/fhandle.c) turns every error but ENOMEM
into ESTALE, so what tells the cases apart is the request, one LOOKUP "."
each. A forgotten file is one LOOKUP ".". A forgotten directory sends LOOKUP
"." and ".." and then reads its parent to find its name: on a mount as dcfs
makes its own (READDIRPLUS offered, infinite timeouts) and a parent that fits
in one reply that is OPENDIR, READDIRPLUS and RELEASEDIR of the parent, whose
entries need full replies with node ids. If the directory is not in the
first reply, the parent is read on with READDIR (READDIRPLUS_AUTO; get_name
stops at the entry) and then asked LOOKUP of the name, and an attribute
timeout of 0 (which dcfs replies for some objects) brings GETATTR of the
directory; on a mount without READDIRPLUS and with expiring attributes it is
GETATTR of the directory, READDIR and LOOKUP of its name. Step 4 answers all
of these; its READDIR entries carry the inode number that the attributes
report, which the kernel compares with the directory's own st_ino
(filldir_one), and the node id comes from the LOOKUP; the raw daemon uses one
number for both. Read in the kernel source, not tested: one reply holds about
25 entries on 6.12 and up to 1 MiB from 6.18 on with dcfs's 256 pages, so on
6.12 the longer list is the ordinary case; an entry timeout of 0 brings the
LOOKUP also with a small parent; every forgotten ancestor is reconnected in
the same way up to the root. On xfs a default mount hands out the 12-byte
handle (0x81); the 8-byte one only with the inode32 option. A freed xfs inode
answers an error to bulkstat after a remount, not after syncfs (its
inactivation is a background worker).

T5 (a request log over the existing guest workloads: every node id in a
request was in an earlier reply, apart from what T4 lists) is not needed for
the codec (14.2). It is the condition of the step that drops the node id
table: that step starts with T5 written against the real list of T4, and
does not land without it.
