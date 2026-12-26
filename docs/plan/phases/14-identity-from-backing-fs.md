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

**State of 14.1-14.5 (reconciled 2026-11-08, slice I1, row F297; evidence
read on main `cec923432`).** None of 14.1-14.5 is built. Today `inodes.id`
is `INTEGER PRIMARY KEY AUTOINCREMENT` and `fuse_gen` is random and nonzero
(`dcfs/schema.sql`, `InsertNewRow` in `dcfs/metadata_cache.cc`, from 4.10
`e973c208e`), and design.md's identity model and the README describe that
scheme. The README's "planned" is right; this file's earlier sentence that
called 14.3 "today" in 14.9 was wrong (fixed below).

| Step | State | Evidence |
|---|---|---|
| 14.1 tests first | not built | `test/qemu/guest/handles.sh` still has `db-wipe-estale` and `nfs.sh` still has `nfs-db-wipe-estale` (the cases that do not survive); no `dcfs/handle_identity*` and no decoder test exist |
| 14.2 handle decoders | not built | no `dcfs/handle_identity.{h,cc}`; `dcfs/file_handle.{h,cc}` keeps the handle bytes, it does not decode ino or generation |
| 14.3 schema and cache identity | not built | `schema.sql` `inodes.id ... AUTOINCREMENT`, random `fuse_gen` |
| 14.4 request path | not built | follows 14.3; uncached nodeids still answer ESTALE |
| 14.5 cleanup and docs | not built | follows 14.4 |
| Decision 2's reserved range | built (as a guard) | `RefuseReservedIno` in `dcfs/backing.cc`, from 23.5 `1554bee1f`; stubs keep their counter |
| 14.10 design half | merged | commits `b5046e0b5`..`a3df90e42`; 14.10b is M4 |

**Design.**
- nodeid = backing inode number; the source root is nodeid 1; refuse a tree
  that exposes backing inode 1 (as libfuse_passthrough does).
- FUSE generation = backing generation, decoded from the backing file handle
  (works for every file type, unlike FS_IOC_GETVERSION). Decoders for the
  tested filesystems: ext4 and xfs `FILEID_INO32_GEN` (1) / `FILEID_INO64_GEN`
  (0x81) (ino, gen); btrfs `FILEID_BTRFS_WITHOUT_PARENT` (0x4d) and
  `_WITH_PARENT` (0x4e) (`struct btrfs_fid`: objectid, root_objectid, gen u32).
- `LOOKUP(nodeid, ".")` / any request for a nodeid with no cached row
  (restart, cache wipe, NFS reconnect): build a backing handle from the inode
  number and open it: ext4 and btrfs accept generation 0 as "any"
  (`ext4_nfs_get_inode`, `btrfs_get_dentry`); xfs needs the exact generation:
  get it with `XFS_IOC_FSBULKSTAT_SINGLE` (CAP_SYS_ADMIN; dcfs is root). Reply
  with the generation actually found; the kernel enforces the match.
- The cache DB is keyed by backing (ino, gen); losing it costs only a cold
  cache. Removed: random generations, `inodes.id AUTOINCREMENT` as identity,
  the power-loss nodeid-reuse analysis (history.md amendment 14).
- Recycling: with exclusive access a backing inode number cannot be reused
  while dcfs still holds the object (the removed-object records added in the original
  plan's step 6.3, audit crash F10, keep an fd until the kernel's last
  FORGET), so the kernel never sees one nodeid for two live objects.
  Out-of-band recycling stays unsupported.

**Decisions (russ, 2026-10-04).**
1. Backing filesystems without a known handle format are not supported:
   refuse to start with a clear error naming the filesystem type.
2. Boundaries (submounts and btrfs subvolumes): the entry is a visible stub
   directory, anything inside returns ENOTSUP, rename/link across returns
   EXDEV; access comes from mounting another dcfs instance over it
   (Phase 15 (The `mount.dcfs` wrapper)). Backing inode numbers at or above 2^63 are refused like inode
   1: that range is reserved for stub nodeids (ext4 is 32-bit, xfs < 2^56,
   btrfs objectids grow up from 256).
3. dcfs was never in production: change the schema freely, no migration.
   Delete the migration code; a cache with another schema version is
   rebuilt with a log line.

**14.1 Tests first (must fail on today's main; quote the output).**
- Invert `handles.sh` `db-wipe-*`: take handles of a file, a directory, a
  symlink and a file in a subdirectory; stop dcfs; delete the cache DB;
  restart; every `fhtest open` must SUCCEED (today: ERR ESTALE) on
  ext4/xfs/btrfs (handles_test matrix).
- `nfs.sh`: hold a file open on the NFS client, wipe the DB, restart dcfs
  (with `exportfs -f`), keep reading without ESTALE (today: ESTALE).
- Recycled inode after a wipe: take a handle, stop dcfs, wipe the DB, recycle
  the inode number on the backing fs (rm + create until reused, with dcfs
  stopped), restart: the old handle gets ERR ESTALE (kernel generation
  check); the new file's handle works. Per filesystem.
- `stat -c %i` through the mount equals the nodeid seen in `fhtest handle`
  (nodeid = backing ino) and the backing `st_ino`.
- Guest test: handle decoders for each format, run at test time on the handles
  `name_to_handle_at(2)` returns on ext4, xfs (inode32 and inode64 mounts) and
  btrfs, never on stored bytes: each handle has the `handle_type` dcfs defines
  and a `handle_bytes` equal to that type's size in bytes (`BTRFS_FID_SIZE_*`
  count 32-bit words; a type without a parent ends before the parent fields, so
  it is shorter than the packed struct), and the decoded ino and generation
  equal the file's `statx` `stx_ino` and the generation the filesystem reports
  for it (`FS_IOC_GETVERSION` or xfs's bulkstat); generation for symlinks and
  devices non-zero where the filesystem provides one. This is the test
  `docs/rules/style/no-uapi-copies.md` asks of the kernel-internal values and
  layouts it admits (row F1092).
- Unit: `LOOKUP(".")` resolution without a cache row returns the backing
  generation; xfs path uses bulkstat; ext4/btrfs path uses generation 0.

**14.2 Handle decoders** (`dcfs/handle_identity.{h,cc}`): parse ino and
generation from backing handles; build an "any generation" handle from an inode
number; xfs bulkstat helper. Unit tests. The xfs bulkstat definitions
(`XFS_IOC_FSBULKSTAT_SINGLE`, `struct xfs_bstat`, `struct xfs_fsop_bulkreq`)
come from `xfs/xfs_fs.h` of trixie's xfslibs-dev, which this step pins into the
sysroot (MODULE.bazel's `sysroot_debs`, with any package its headers include)
and includes. The handle layouts are kernel-internal: `FILEID_*` and
`struct fid`'s `i32`, `include/linux/exportfs.h:fid`, btrfs's
`struct btrfs_fid` and `BTRFS_FID_SIZE_*`, and xfs's `struct xfs_fid64` and
`XFS_FILEID_TYPE_64FLAG`, `fs/xfs/xfs_export.h:xfs_fid64` (not `xfs_fs.h`'s
`xfs_fid_t`, which is the `XFS_IOC_PATH_TO_HANDLE` format), each read at Linux
v6.18, the release tag of the test kernel's 6.18 series, whose patch release
floats; the step defines them itself and follows
`docs/rules/style/no-uapi-copies.md` (row F1092). Before it defines
`FILEID_BTRFS_WITH_PARENT`, it checks in the guest which `name_to_handle_at(2)`
flags make btrfs return that type.

**14.3 Schema and cache identity:** `inodes.id` = backing ino (no
AUTOINCREMENT), `fuse_gen` = backing generation, identity check by (ino, gen,
handle bytes, btime) unchanged; delete Migrate's upgrade paths (decision 3);
update `UpsertInode`, population, recovery, removed-object records.
With the schema change, set `Target = TRUE` in `formal/IdentTrace.cfg` and in
every `formal/trace_tests/ident_*.cfg` variant (the traced code is then Phase
14's identity: `T_IdReply` lets a nodeid come back once its row went and the
kernel holds none); point `ident_nodeid_reused`,
`ident_nodeid_reused_while_held`, `ident_nodeid_reused_twice` and
`ident_generation_changed_after_forget` in `formal/BUILD.bazel` at the default
cfg; then drop `ident_nodeid_reused_today` and `trace_tests/ident_target.cfg`.

**14.4 Request path:** entry/attr replies use the new nodeid/generation; any
request for an uncached nodeid resolves through 14.2 (open by inode number,
statx, upsert row) instead of ESTALE; `ParentOf` and `..` resolution use it
too.

**14.5 Cleanup and docs:** remove random generations and their tests, update
design.md identity model, README Limitations (remove "handles do not survive
a cache wipe"), docs/conformance.md if pjdfstest changes.

**14.6 Review:** a read-only audit of the new identity code against the race,
crash and tri-state rules before merge.

Owner: Opus (identity invariants), one step at a time; test-first per item.
Order: Phase 13 (Connected backing fds) first (small, independent), then Phase 14 (Identity from the backing filesystem) (both touch
`OpenNode`).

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

russ, after the trial: "Node IDs already is something that requires
backwards compatibility, or at least robust detection if the NFS server
asks for a node ID generated in a dcfs version that's no longer
compatible." The kernel's FUSE export operations put dcfs's nodeid and
generation into every NFS file handle; those handles live on clients
across server reboots and dcfs upgrades, and knfsd asks dcfs about them
without a LOOKUP first. Once 14.3 is built (it is not yet: see "State of
14.1-14.5" above), the nodeid is the backing inode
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
