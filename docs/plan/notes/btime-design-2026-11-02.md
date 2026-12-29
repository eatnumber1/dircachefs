# F332: design of the birth-time (btime) fix

Row F332 (F226), 2026-11-02. Status: revised after the Opus review of
2026-11-02 (4 HIGH, 11 MED or LOW findings), and again after a second
Opus review of the revision (2 HIGH, 1 MED, 5 LOW), each finding disposed
of in appendix A, under Main's rulings below, for Main before any code.
Written under
[design from the intent](https://github.com/eatnumber1/bedrock/blob/main/docs/rules/process/design-from-intent.md),
[formal model everything](/docs/rules/process/formal-model-everything.md)
and [the production path first](/docs/rules/process/design-note-path.md).
Code is cited by path and symbol
([cite by symbol](https://github.com/eatnumber1/bedrock/blob/main/docs/rules/style/cite-by-symbol.md)), in this checkout
(main at `1c3435c1`); the kernel is Linux v7.3-rc7, libfuse 3.19.0-rc0
(the pin is 3.18.2, in `MODULE.bazel`, which S5 re-reads), the man pages
man-pages 6.7. Kernel and libfuse code is cited by path and function, as
the brief of this round asks, without the line that
[kernel citation form](https://github.com/eatnumber1/bedrock/blob/main/docs/rules/style/kernel-citation-form.md) gives
comments.
What was not verified is marked **(unverified)**.

**The rulings this revision follows** (Main, 2026-11-02):

- **R1** (was Q1): unknown is NULL in the cache and an explicit state in
  the type (`std::optional`), not the 0 sentinel. A btime of 0 (the
  epoch) is a real value. dcfs never ran in production, so the migration
  costs nothing: the schema slice is in, not conditional.
- **R2** (Q2): a known btime is kept when a reply omits it.
- **R3** (Q3): no repair of rows that already hold a dummy.
- **R4** (Q4): serving btime is step 25.40. Today's divergence is
  recorded in `docs/design.md`, whose source is a rule file under
  `docs/rules/design/`.
- **R5** (Q5 b): the wider model, with `Refresh` (`UpdateAttr`) and
  `formal/IdentTrace.tla`. Every contract goes in the model.
- **R6** (Q6): stub columns are NULL for unknown, written through the
  helper.
- **R7** (russ, 2026-11-02): before any fix, every case gets a failing
  test that shows it and a model configuration that shows the gap.
  Section 5 has one row per case. Every fix slice comes after its model
  configuration has merged, and its red test is the fix slice's first
  commit (R8).

**The rulings on section 7's questions** (Main, 2026-11-03):

- **R8** (QA): no test lands asserting today's wrong outcome. A red test
  is not a merge of its own: it is the first commit of its fix slice,
  tests only, shown failing on the unchanged code, and test and fix land
  together. For a case whose fix is deferred (C10, 25.40), the model's
  known-bug configuration is the record.
- **R9** (QB): the root check (C7) may be a row of its own; this note
  keeps it in F332 as S7.
- **R10** (QC): C8 gets a model cell (section 5).

## 0. What F226 got right, and what it missed

F226 says `BindAttrs` in `dcfs/metadata_cache.cc` copies `stx_btime` into
the row without checking `STATX_BTIME` in `stx_mask`, and calls this
"unexposed today" because FUSE replies carry `struct stat`. The first half
holds. The second does not: **btime is already identity evidence**, at
three sites, so the unchecked copy can already lose a live object. A
fourth identity check ignores btime altogether.

- `FindMatchingRows` (behind `cache::UpsertInode`) compares the stored
  btime with the probe's when `new_btime_known`: the mask bit is set and
  the value is nonzero.
- `VerifyBackingIdentity` in `dcfs/backing.cc` compares them when
  `btime_known`: the mask bit, a nonzero found value and a nonzero stored
  value. A mismatch forgets the row (`ForgetStale`) and replies ESTALE.
- `RecordChild` in `dcfs/backing.cc` compares `cached.btime` with the raw
  `child.stx.stx_btime`, with no mask check, to decide whether to call
  `ReconcileAttrs` before `cache::UpsertInode`.
- The start's root check in `dcfs/main.cc` (after `backing::ProbeRoot`)
  compares the root row's `backing_ino`, its `backing_gen` (0 agrees) and
  its handle with the backing root's, and not btime: `RootIdentity`
  (`dcfs/migrate.h`) carries none.

[identity-match](/docs/rules/design/identity-match.md) is the rule: "the
birth times match, when both are known". The btrfs case it guards is
audit F6 (a reissued identical handle after btrfs's own power loss).

**The failure.** statx(2) (man-pages 6.7, "If a filesystem does not
support a field ... a dummy value will be filled in for compatibility
purposes if one is available") allows a reply whose `STATX_BTIME` bit is
clear and whose `stx_btime` is nonzero. Call it a poisoned reply. Then:

1. A probe gets a poisoned reply. `FindMatchingRows` treats its btime as
   unknown (the bit is clear), so the existing row matches, and
   `UpdateMatchingRow` (through `BindAttrs`) overwrites the stored real
   btime with the dummy. `InsertNewRow` stores the dummy in a new row.
   `cache::UpdateAttr` (behind `WriteAttrs`, after any attribute statx)
   stores it with no identity check of its own. A poisoned listing goes
   the same way: `RecordChild`'s raw compare calls it different, skips
   `ReconcileAttrs`, and its `UpsertInode` stores the dummy.
2. The next probe or reopen gets the real btime with the bit set. Both
   values are known and nonzero, and they differ.
   `VerifyBackingIdentity` forgets the row and replies ESTALE;
   `UpsertInode` drops the row as stale and makes a new one.

Either way a live object loses its nodeid: the identity model's
`ServedWhileLive` (`formal/ident.tla`) is violated.

**Exposure.** In-kernel filesystems do not fill dummies (Linux v7.3-rc7
throughout). `vfs_getattr_nosec` (`fs/stat.c`) zeroes the `kstat`, and
`cp_statx` (`fs/stat.c`) copies `stat->btime` whatever the mask. These set
btime only together with the bit: `ext4_getattr` (`fs/ext4/inode.c`: only
if the inode fits `i_crtime`), `xfs_vn_getattr` (`fs/xfs/xfs_iops.c`: only
v3 inodes), `btrfs_getattr` (`fs/btrfs/inode.c`: always) and
`shmem_getattr` (`mm/shmem.c`). A FUSE backing can pass a dummy:
`fuse_do_statx` (`fs/fuse/dir.c`) copies `sx->btime` whatever `sx->mask`
says. So today's exposure to dummies is a FUSE backing, a filesystem out
of tree **(unverified: none surveyed)**, or a fault.

**NFS reports a known btime of 0** (verified for this revision; the
review marked it a suspect). `nfs_getattr` (`fs/nfs/inode.c`) strips
`STATX_BTIME` from the request only when the server's `fattr_valid` lacks
`NFS_ATTR_FATTR_BTIME`, which `_nfs4_server_capabilities`
(`fs/nfs/nfs4proc.c`) clears only when the server does not list
`FATTR4_WORD1_TIME_CREATE` among its supported attributes. Otherwise it
sets `result_mask` to `nfs_get_valid_attrmask(inode) | request_mask`, so a
requested `STATX_BTIME` is reported, with `NFS_I(inode)->btime`: zero
from inode init, and set only from a fattr that carries a btime. knfsd
lists `TIME_CREATE` in its static supported set (`fs/nfsd/attr4.h`, which
`nfsd4_encode_fattr4_supported_attrs` in `fs/nfsd/nfs4xdr.c` copies) but
drops it per object when the exported filesystem's statx lacks
`STATX_BTIME` (`nfsd4_encode_fattr4`: "underlying FS does not offer btime
so we can't share it"). So an NFSv4 client of a knfsd that exports a
filesystem without btime (ext4 with 128-byte inodes, say) reports
`STATX_BTIME` with a btime of 0 for every object, and the same 0 each
time.

Under R1 that is a known epoch-0 btime, and dcfs follows it. It is what
the backing (the NFS client) reports, consistently per object, and
`Agree` of two known zeros holds, so no object loses its nodeid; since
every object there has the same 0, the btime tells none apart, and the
identity rests on the other evidence (the handle's generation), as on a
backing without btime. A guard for this case would have to tell this 0
from a real epoch, which the reply cannot. The risk left is a server
whose report for a live object changes from 0 to a real btime (the
exported filesystem replaced under the same handles): ESTALE, as for any
backing whose btime changes for a live object, and the same class as the
model's `limitations/ident_net_same_identity`.

**A second divergence, from the model.** A reply without btime (bit
clear, field 0) overwrites a stored known btime with 0 and loses the F6
evidence. The model keeps it: `Upsert` in `formal/ident.tla` writes
`rows |-> [rs EXCEPT ![e].bt = IF i.bt # 0 THEN i.bt ELSE @]`. On the
in-kernel backings above a live object does not stop reporting btime
**(unverified: no in-kernel case found)**; a FUSE backing can, and a
remount of an NFS export whose server stopped listing `TIME_CREATE` does
for every object at once.

**A third, about what is served.** `MakeFuseOps` (`dcfs/fuse_ops.cc`)
sets no `statx` op, so through dcfs a statx never reports `STATX_BTIME`
while the backing does. That diverges from
[behave like the backing](/docs/rules/design/behave-like-backing.md) and
is not recorded as a decision in `docs/design.md`. It is step 25.40
"Support FUSE_STATX" (`docs/plan/phases/25-style-convergence.md`; R4), and
`docs/plan/notes/fuse-features-survey-2026-10-18.md` recommends
`ops.statx`.

**A fourth: the epoch is unknown.** Today 0 means unknown everywhere: in
the rows, in `events::Probe` and `events::IdentityCheck`, in the nonzero
tests of `FindMatchingRows` and `VerifyBackingIdentity`, and in the
recorder's `IdentityResolved`. A real epoch-0 btime (the NFS case above,
or an image built with `SOURCE_DATE_EPOCH=0` **(unverified that a
filesystem keeps it as btime)**) is treated as unknown, so it tells no
object from another. Under R1 this is a case of its own (C3).

## 1. Intent

dcfs behaves like the backing filesystem. For btime that means:

- **Now** (btime used, not served): dcfs's identity decisions rest only on
  btimes the backing reported, with `STATX_BTIME`; a btime of 0 so
  reported is a real value. A btime the backing did not report is never
  stored, compared or traced as known, and never overwrites a known one of
  the same object. An object keeps its nodeid while it lives, whatever the
  backing put in a field it disclaimed.
- **Once served** (25.40): a statx through dcfs reports the row's known
  btime, kept from the backing's last report of it, and sets
  `STATX_BTIME` exactly when the row knows one. On a backing that never
  reports btime, dcfs never does. Rename keeps an object's birth time; a
  replaced or copied object has its own.

The second bullet differs from the backing in one case, by R2: once the
backing stops reporting btime for a live object, dcfs goes on serving the
last one it reported. The kernel does the same for a FUSE inode
(`fuse_change_attributes_common` in `fs/fuse/inode.c` sets
`FUSE_I_BTIME` on a reply with `STATX_BTIME`, and nothing clears it), so
an application sees the same through any FUSE filesystem. Slice S6
records the difference in `docs/design.md`, beside R4's.

### 1.1 The production path

Every btime dcfs handles goes this way, from the first input to the last
output. Steps P1-P7 are what the slices (section 6) name.

| Step | What happens | Where |
|---|---|---|
| P1 | The backing's statx, asking `kAttrMask` (`STATX_BASIC_STATS \| STATX_BTIME`) | `dcfs/backing.cc`: `ProbeObject`, `ProbeRoot`, `VerifyBackingIdentity`, `StatNode` and the other attribute stats behind `WriteAttrs`, `RecordChild`'s listing; `backing::Statx` in `dcfs/backing_syscalls.h` |
| P2 | Deciding whether the btime is known (today: inline at each site, and not at all in `BindAttrs`, `WithStatx`, `ProbeOf`, `RecordChild`) | new: one helper, slice S1 |
| P3 | The identity compares | `FindMatchingRows`, `VerifyBackingIdentity`, `RecordChild`, and the start's root check in `dcfs/main.cc` (which ignores btime today) |
| P4 | The row writes, each under its rule (table below) | `BindAttrs`, called by every writer below; columns `kAttrColumns` in `dcfs/sql_statements.h`, `inodes.btime_s`/`btime_ns` and `stubs.btime_s`/`btime_ns` in `dcfs/schema.sql` |
| P5 | The row reads | `DecodeAttr` into `CachedAttr::btime` (`dcfs/metadata_cache.h`), `GetStub`, `kAttrNulls` (the stub half of `kSqlListDir`), `WithStatx`, `SameAttrs`; the checker's `kAttrMissing` (`dcfs/testonly/invariant_checker.cc`) |
| P6 | The protocol events and the trace | `ProbeOf` into `events::Probe`; `events::IdentityCheck` (`dcfs/protocol_events.h`); `Key`, `KeyOf`, the recorder's row reads and `IdentityResolved` in `dcfs/testonly/trace_recorder.cc`; `formal/IdentTrace.tla` |
| P7 | The reply to the kernel | today `FuseRequest::ReplyAttr(const struct stat&, ...)` (no btime); with 25.40 a `fuse_reply_statx` from a new `statx` op |

**P4, writer by writer.** R2 keeps a known btime only where dcfs has
already decided that the reply is the row's object; elsewhere the row
takes what the reply says, through the helper (NULL when unknown).

| Writer | Statement | What established the object | Rule |
|---|---|---|---|
| `UpdateMatchingRow` (`UpsertInode`, a match) | `kSqlUpdateMatchingRow` (`kAttrAssignments`) | `FindMatchingRows` (P3) | keep |
| `UpdateAttr` (`WriteAttrs`) | `kSqlUpdateAttr` (`kAttrAssignments`) | an identity-verified descriptor: `RefreshAttrs` and `RecordNewLink` through `StatNode` → `OpenNode` → `VerifyBackingIdentity`, `RefreshAttrsFromFd` and `FillHeldAttrs` on a descriptor verified when opened; `ReconcileAttrs` after `RecordChild`'s compare (P3); for the root row (`cache::kRootInode`), `OpenNode` → `OpenRoot`, which verifies nothing (the mount's root descriptor), the root having been established by the start's root check (P3) | keep |
| `UpsertRoot` (`InitRoot`) | `kSqlUpdateRoot` (`kAttrAssignments`) | the start's root check (P3) | keep |
| `InsertNewRow` (`UpsertInode`, no match) | `kSqlInsertNewRow` | a new row | the helper's value |
| `ReinstateInode` (`RecordRelinked`) | `kSqlReinstateInode`, an INSERT | the held descriptor of a removed record | the helper's value |
| `SetRefused` | `kSqlInsertStub` (`kAttrPlaceholders`); `kSqlUpdateStubAttr` (`kAttrValues`) | nothing: a stub stands for a name, and the filesystem mounted there may be another | overwrite, through the helper |

Two choices in this table. **`UpsertRoot` keeps** (the review suggested
overwriting): the root check has established the root as `FindMatchingRows`
establishes a row, and with C7's fix it compares btime too. Keeping never
refuses a start, since an unknown btime on either side agrees, and it keeps the
F6 evidence that lets a later start tell another root from this one.
**`ReinstateInode` takes the helper's value**: the removed record's row was
deleted from the database at the unlink (phase 3), so there is no stored btime
for R2 to keep; the copy in `DirCacheFs`'s memory is not a row, and the model
(which keeps no row in a removed record) does not carry it. The statements that
keep are exactly the three users of `kAttrAssignments`, so the keep rule
(`btime_s = COALESCE(?, btime_s), btime_ns = COALESCE(?, btime_ns)`, the
positional binds unchanged) goes there once, and `kAttrValues` (only
`kSqlUpdateStubAttr`) overwrites. Should Main rule that `UpsertRoot` overwrites,
`kSqlUpdateRoot` gets its own assignment list: that is the split the review
asked for, needed only then.

At P7 the kernel side is fixed (Linux v7.3-rc7). LOOKUP, READDIRPLUS and
GETATTR carry `struct fuse_attr`, which has no btime.
`fuse_update_get_attr` (`fs/fuse/dir.c`) sends FUSE_STATX only when the
caller asks for more than the basic stats and `!fc->no_statx`; an ENOSYS
reply sets `no_statx` for the connection and falls back to GETATTR.
`fuse_change_attributes_common` (`fs/fuse/inode.c`) records `i_btime` and
`FUSE_I_BTIME` only when the reply's mask has `STATX_BTIME`. libfuse's
`_do_statx` replies ENOSYS when `op.statx` is null, which is today's dcfs
(`lib/fuse_lowlevel.c`, read at 3.19.0-rc0, under `HAVE_STATX`; the
pinned 3.18.2 is S5's first check).

## 2. Requirements

Each has an id; section 4 names the tests of each, section 5 the cases.

| Id | Requirement | Holds today? |
|---|---|---|
| B1 | A btime is known exactly when the reply sets `STATX_BTIME`; its value, 0 included, is then real. P2 decides it once, into a `std::optional<struct timespec>`; P3, P4, P5 and P6 use only that decision. | no: `BindAttrs`, `WithStatx`, `ProbeOf` and `RecordChild` read the raw field, and the other sites treat 0 as unknown |
| B2 | A poisoned reply (bit clear, field nonzero) is a reply without btime: nothing of its field is stored, compared, traced or served. | no: stored by every P4 writer, then compared (section 0) |
| B3 | On a backing that never reports btime, every row's btime is NULL and identity rests on the other evidence (as the `MC_ident*.cfg` configurations without `"btime"` in `Evidence`); on one that does, every probed object's row holds it. | no: 0 is stored, not NULL; a dummy-filling backing stores dummies (B2) |
| B4 | A reply without btime keeps a row's known btime in the writers that keep (section 1.1), and the others write NULL. | no: `BindAttrs` writes 0 over it |
| B5 | Rename keeps the object's row and btime. Replace leaves the name on the source's row, and the replaced row goes. A copy is a new object with its own btime. A hard link shares the row. Through dcfs (after 25.40), statx reports the same as the backing in each case. | rows: yes **(unverified: no test asserts btime across rename)**; served: no (P7) |
| B6 | Cache rows compatibility: v7 maps a v6 row's `btime_s = 0, btime_ns = 0` to NULL, in `inodes` and in `stubs`, and keeps a nonzero one; v7 code reads NULL as unknown and 0 as the epoch. | no: there is no v7 (`kSchemaVersion` is 6) |
| B7 | FUSE replies: GETATTR, LOOKUP and READDIRPLUS carry no btime (the protocol has none). A FUSE_STATX reply (25.40) sets `STATX_BTIME` exactly when the row knows a btime, with the row's value (kept from the last report, R2), and never a dummy. | n/a until 25.40 |
| B8 | Every identity compare of P3 (all four) uses one compare, `BtimesAgree`, the model's `Agree`: unknown on either side agrees, and two known values, the epoch included, agree when equal. | no: `RecordChild` compares raw values; the root check ignores btime; the others treat 0 as unknown |
| B9 | The trace: `events::Probe`, both sides of `events::IdentityCheck` and the recorder's `Key` carry known-versus-unknown, so a known epoch differs from unknown, and the recorder's `IdentityResolved` computes its `"bt"` outcome from the flags; every committed `WriteAttrs` is reported after its commit, and the recorder writes an ident `"refresh"` line for it, which `formal/IdentTrace.tla` maps to the model's `Refresh`; every ident line carries the row's btime known flag. | no: no flag on `Probe` or on `IdentityCheck`'s row side; `Key`, the row reads and `IdentityResolved` turn NULL and 0 into one; no ident line for an attribute write |
| B10 | The invariant checker accepts a valid row whose btime is NULL, and rejects a row with one of `btime_s`, `btime_ns` NULL and not the other. | no: `kAttrMissing` counts a NULL btime as a missing attribute |
| B11 | A stub's btime is its boundary root's, from the last `SetRefused`, NULL when unknown (R6). | no: the columns are NOT NULL, and the raw field is stored |

B5's replace and copy and B3's two kinds of backing are facts of the
backing that dcfs inherits through P1 and P4. They are listed so that the
served behaviour (P7) is tested on them, not because today's code is
suspected there.

## 3. The model

**Yes, model cells.** btime is identity evidence, and identity is
modelled (`formal/ident.tla`, checked through `formal/MCident.tla`,
registry row `dcfs_identity` in `tools/repo_shape_models.txt`, trace spec
`formal/IdentTrace.tla`). The model cannot see any case today: `Btime(o)`
is `GenOf[o]` when `"btime"` is in `Evidence` and 0 otherwise, fixed per
configuration, so a probe never reports btime unknown or with a dummy; no
action rewrites a served row's `bt` (`Access` "changes nothing" for a
served request); stub rows carry no `bt`; and the start compares no root
btime.

### 3.1 Constants

- `BtimeMayDrop` (a boolean). When TRUE, a probe of an object whose
  filesystem has `"btime"` may report it omitted or poisoned (below).
- `ZeroBt` (a number): the model's value for the code's btime 0, the
  epoch. The model keeps 0 for unknown, and `GenOf` values are nonzero, so
  a configuration that gives an object the code's epoch sets `ZeroBt` to
  that object's `GenOf`, and one that needs an epoch no object has sets a
  value no `GenOf` takes. Code and model then map one to one: unknown is
  0, the epoch is `ZeroBt`, and any other btime is itself. The existing
  configurations set `ZeroBt = 0`, which makes it inert: with no member in
  `BtimeBugs`, `ZeroBt` is read only by `"zero_unknown"` and
  `"unknown_as_zero"`.
- `BtimeBugs`, a set of names, each putting back one behaviour (section 5
  says which are today's code). One constant rather than a boolean per
  bug: thirteen booleans would add thirteen lines to each of the identity
  configurations (`MC_ident*.cfg`, `known_bugs/ident_*.cfg`,
  `limitations/ident_*.cfg`, `trace_tests/ident_*.cfg`); a set adds one,
  `BtimeBugs = {}`, and each known-bug cell names its member. The existing
  `Bug*` booleans stay as they are. The members: `"upsert_raw"`,
  `"upsert_overwrite"`, `"refresh_raw"`, `"refresh_overwrite"`,
  `"stub_raw"`, `"stub_keep"`, `"record_child_raw"`, `"zero_unknown"`,
  `"unknown_as_zero"`, `"reinstate_raw"`, `"root_raw"`,
  `"root_overwrite"`, `"root_no_btime"`, `"trace_zero_unknown"`.
- `SwapRootBt`, `"same"` or `"other"`: whether a `Swap` gives the backing
  root the same btime or another one (another one only with `"btime"` in
  `Evidence`).

`BtimeMayDrop` reaches the root's probes too, but only before the swap
(section 3.2, "The root"): that constraint is what keeps the fixed spec
of the root configurations true, and section 3.4 says why the case it
leaves out needs no configuration of its own.

### 3.2 Operators and actions

- **Known and agree.**
  `KnownBt(v) == v # 0 /\ ~("zero_unknown" \in BtimeBugs /\ v = ZeroBt)`, and
  `BtAgree(x, y) == ~KnownBt(x) \/ ~KnownBt(y) \/ x = y`, which replaces `Agree`
  for `bt` in `SameObject` and `UpsertMatch` (`gen` keeps `Agree`).
- **The probe result, split** (the first HIGH finding). `Seen(o)` is the set of
  identities a probe of `o` may get: `IdentOf(o)` with a field `raw` beside
  `bt`. Reported: `bt = raw = Btime(o)`. With `BtimeMayDrop` and `Btime(o) # 0`,
  also omitted (`bt = 0`, `raw = 0`) and poisoned (`bt = 0`, `raw = d` for each
  `d` in `{GenOf[x] : x \in Objs} \ {Btime(o)}`). Matching (`UpsertMatch`,
  `SameObject`) reads only `bt`, as the code's compares check the mask bit;
  `raw` is read only by a writer under a `"..._raw"` member and by the listing's
  compare under `"record_child_raw"`. A poisoned probe therefore matches its
  row, as in the code, and the loss comes at the next probe or reopen (section
  0, steps 1-2).
- **Who probes.** `Lookup` (also a READDIRPLUS entry, so `RecordChild`'s
  path), `Create`, `ProbeStat` (into the probe, with `raw`, for
  `ProbeRead`'s `Record`), `DotLookup`'s new row, `Refuse`, `Refresh` and
  `Relink` draw from `Seen`; the start's root probe and `RefreshRoot` draw
  from `RootSeen` (below). **`Resolve` stays
  deterministic**, with `IdentOf`: it is the ground truth that
  `HeldResolvesToItsObject` and the other properties read, and the
  start's `Confirmed` goes through it. A btime dropped at verify time is
  harmless (`VerifyBackingIdentity` checks the mask, and unknown agrees),
  so no reopen needs a drop. `RowsOf` and `ReuseDetected` keep `IdentOf`.
- **The writers.**
  ```
  Written(old, i, raw, over) == LET v == IF raw THEN i.raw ELSE i.bt IN IF ~over /\ ~KnownBt(v) THEN old ELSE IF ~KnownBt(v) /\ "unknown_as_zero" \in BtimeBugs THEN ZeroBt ELSE v
  ```
  `FileRow` (a new row: `Upsert`'s insert, `DotLookup`) writes
  `Written(0, i, "upsert_raw" \in BtimeBugs, TRUE)`; `Upsert`'s match branch
  writes
  `Written(@, i, "upsert_raw" \in BtimeBugs, "upsert_overwrite" \in BtimeBugs)`,
  which with no member is today's model rule `IF i.bt # 0 THEN i.bt ELSE @`.
- **`Refresh(r)`**, a new action: a request on a nodeid the kernel or an
  NFS client holds, whose row is a file row and whose `Resolve(r)` reaches
  an object `x` (an identity-verified descriptor), statx of `x`:

```
rows'[r].bt = Written(rows[r].bt, i, "refresh_raw" \in BtimeBugs, "refresh_overwrite" \in BtimeBugs)
```
for some `i` in `Seen(x)`. It stands for every `WriteAttrs` caller on a file
row: `RefreshAttrs` (`StatNode`), `RefreshAttrsFromFd`, `FillHeldAttrs` (a held
descriptor, verified when opened), `RecordNewLink` (`StatNode` on the link's
source) and `ReconcileAttrs` (after `RecordChild`'s compare, a write that the
model's `Upsert` match branch already is). The root row's writes are
`RefreshRoot` (below). With no drop and a verified `Resolve` it writes the value
already there; under `BugSkipVerify`, whose `Resolve` may reach another object,
it can write that object's btime into the row, so it adds states to the
`BugSkipVerify` cells too.
- **Stubs.** `StubRow` gains `bt` and a ghost `bobj`, the boundary
  object it was last refused for (checking only, as `obj`). `Refuse(n)`
  writes both for a new stub and, now, rewrites both for an existing one
  (`SetRefused`'s update, `kSqlUpdateStubAttr`), from some `i` in
  `Seen(bName[n])`: `bt` is `i.raw` under `"stub_raw"`, else `i.bt`; an
  unknown one keeps the old `bt` under `"stub_keep"` and is `ZeroBt` under
  `"unknown_as_zero"`, else 0.
- **`Relink(r, n)`**, a new action (the model has no LINK today): LINK of the
  object `rec[r]` that a removed record holds to a free name `n`
  (`DirCacheFS::LinkRemoved` → `RecordRelinked` → `ReinstateInode`, an INSERT),
  when `Up`, `Idle`, `Answering`, `rec[r] # None`, `~rows[r].ex` and
  `bName[n] = None`. It writes
  ```
  rows'[r] = [FileRow(rec[r], i, kin[r].gen) EXCEPT !.bt = Written(0, i, "reinstate_raw" \in BtimeBugs, TRUE)]
  ```
  for some `i` in `Seen(rec[r])`; `bName'[n] = rec[r]`; `rec'[r] = None`;
  `MarkDirty({r})`; `nextId` unchanged. It is the one writer of a row for an
  object that has none, from a held descriptor. Two choices, both the code's:
  - **It keeps the nodeid's generation.** `LinkRemoved` passes the removed
    record's `row.fuse_gen` to `RecordRelinked`, which binds it in
    `ReinstateInode`, and replies `entry.generation = row.fuse_gen`. The
    model's removed record keeps no row (`Unlink` sets
    `rows'[r] = NoRow`), but a removed record exists only while the kernel
    holds the nodeid (`Unlink` sets `rec` only where `kin[r].held`, and
    `Evict` clears both), so `kin[r].gen` is that generation. A `Relink` that
    minted a fresh one would make the fixed spec fail `ServedWhileLive`:
    an NFS handle taken before the unlink carries the old generation, and
    `DotAnswer` would answer the new one.
  - **It clears `rec[r]`.** `LinkRemoved` erases the removed record
    (`removed_.erase`) once `RecordRelinked` succeeds. This decides
    whether C9c can fail: `Resolve(r)` answers `rec[r]` before it reads
    the row, so while `rec[r]` stays the reinstated row's btime is never
    compared, until `Evict`. With `rec[r]` cleared, the next `Resolve(r)`
    goes through `SameObject` on the new row, and a dummy there is ESTALE
    for a live object.

  The bounds of `MC_ident_btime_drop.cfg` reach a removed record: C9c's
  cell shows it (S0a: look `a` up, unlink it while the kernel holds it,
  the client takes its handle, `Relink`). S0a added two guards, recorded
  in Appendix A: `Relink` needs `rec[r]` alive, and `Refresh` a nodeid no
  removed record holds.
- **The root.** Variables `rootBt` (the backing root's btime, 0 without
  `"btime"`), `dbRootBt` (the root row's) and a ghost `dbRootOf` (the
  `rootBt` that `dbRootBt` was last written from, as `bobj`).
  - **`Init`**:
    ```
    rootBt = IF "btime" \in Evidence THEN Max({GenOf[o] : o \in Objs}) + 1 ELSE 0
    ```
    (a btime no file has), and `dbRootBt = dbRootOf = rootBt`: the database is
    populated, as `Init`'s `dbSid = sid` says.
    Starting `dbRootBt` at 0 would make the first `Start` agree with any
    root, and C7's base configuration fail in the fixed spec.
  - **`Swap`** sets `rootBt' = rootBt + 1` when `SwapRootBt = "other"`
    and `"btime" \in Evidence`.
  - **`RootSeen`**, the root probe's results: reported,
`[bt |-> rootBt, raw |-> rootBt]`; and, when `BtimeMayDrop`, `rootBt # 0` and
`swaps = 0`, also omitted (`bt = raw = 0`) and poisoned (`bt = 0`, `raw = d`
    for each `d` in `{GenOf[o] : o \in Objs} \cup {rootBt + 1}`, less
    `rootBt`). The drop is constrained to the backing before the swap
    (the second review's first HIGH finding): a root probe after the
    swap that omits btime leaves the start nothing but the handle and
    the generation to tell the two roots apart, which is
    `limitations/ident_net_same_identity`'s evidence (`NfsEvidence`), and
    `HandlesResolveToTheirObject` fails there in the fixed spec too.
    Section 3.4 says why that case needs no configuration of its own.
  - **The start** probes the root from `RootSeen`: `Start` requires
    `BtAgree(dbRootBt, p.bt)` for its probe `p` unless the bug
    `"root_no_btime"` is on, and `StartRefused` takes the other case as it
    takes another `sid`. Both write `dbRootBt` and `dbRootOf' = rootBt`;
    `Start` writes
    ```
    dbRootBt' = Written(dbRootBt, p, "root_raw" \in BtimeBugs,
                        "root_overwrite" \in BtimeBugs)
    ```
    and `StartRefused`, a new database, writes
    ```
    dbRootBt' = Written(0, p, "root_raw" \in BtimeBugs, TRUE)
    ```
    `Wipe` sets both to 0.
  - **`RefreshRoot`**, a new action (the second review's MED finding):
    every `WriteAttrs` of the root row, which goes through `OpenRoot` and
    no `VerifyBackingIdentity` (`RefreshAttrs` of `cache::kRootInode`, a
    GETATTR of `/`). When `Up`, `Idle` and `Answering`, for some `p` in
    `RootSeen`, it writes
    ```
    dbRootBt' = Written(dbRootBt, p, "refresh_raw" \in BtimeBugs,
                        "refresh_overwrite" \in BtimeBugs)
    ```
    and `dbRootOf' = rootBt`. The same members as `Refresh`, since both are
    `cache::UpdateAttr` (`kSqlUpdateAttr`).
- **A ghost for the listing's compare.** `cmpSplit` (history, as
  `badMade`): `Lookup` sets it when, for a row with the probe's inode
  number, the listing's btime compare (`row.bt = i.raw` under
  `"record_child_raw"`, else `BtAgree(row.bt, i.bt)`) differs from
  `BtAgree(row.bt, i.bt)`. It stays FALSE in the fixed spec, so it adds no
  state.
- **The recorder's reading** (C8, R10). The recorder computes the `"bt"`
  outcome of a resolve line (`IdentityResolved`) and the btime part of a
  key (`Key`) from the same row and probe values that dcfs compares, with
  its own test of known (today: nonzero). The model states that test as
  an operator beside `KnownBt`, as `cmpSplit` states `RecordChild`'s
  compare:
  `TracedKnown(v) == KnownBt(v) /\ ~("trace_zero_unknown" \in BtimeBugs /\ v = ZeroBt)`,
  and the outcome either side gives, from the two known flags and the
  values, as
  ```
  BtOutcome(kx, ky, x, y) == IF ~kx \/ ~ky THEN "unknown" ELSE IF x = y THEN "same" ELSE "other"
  ```
  It adds no variable and no state. It checks the recorder's rule, not
  its C++, which the unit tests T21, T22 and T28 check.

### 3.3 Properties

`ServedWhileLive` already catches a live object's lost nodeid, and
`ReuseDetected` and `HeldResolvesToItsObject` keep holding with drops.
Seven new ones name the sites and the causes that the existing ones
cannot:

- `LiveRowMatches` (the `FindMatchingRows` site): a live object's file row
  matches the object's probe,
  ```
  \A r \in FileRowIds(rows) : bState[rows[r].obj] = "alive" => UpsertMatch(rows[r], IdentOf(rows[r].obj))
  ```
  It is listed only in configurations without `ProbeByName`, `VolatileHandles`
  and `Swap`, where a live object's row may rightly stop matching: the btime
  ones below. It is needed because under `"upsert_raw"` the reopen site
  (`ServedWhileLive`) fails first and TLC reports the shortest trace.
- `CompareAgrees == ~cmpSplit` (the `RecordChild` site, B8). It catches
  the listing's compare only: whether `ReconcileAttrs` runs, which the
  model has no state for (it models no out-of-band attribute change).
  The dummy that a poisoned listing stores is not the compare's doing:
  `RecordChild`'s `cache::UpsertInode` stores it, through `BindAttrs`
  (`UpdateMatchingRow` or `InsertNewRow`), which is `"upsert_raw"`, so
  `CompareAgrees` cannot fail for it. Its property is `KnownBtimeKept`
  (the dummy written over the row's known btime by `Upsert`'s match
  branch), or `LiveRowMatches` and `ServedWhileLive` at the next probe or
  reopen; the model's `Lookup` stands for a READDIRPLUS entry too, so
  C1a's and C1b's cells already reach it.
- `KnownBtimeKept`, an action property (the third HIGH finding): within
  a run, a file row that keeps its object keeps a known btime,

```
[][(Up /\ Up') => \A r \in Ids : rows[r].ex /\ ~rows[r].stub /\ rows'[r].ex /\ rows'[r].obj = rows[r].obj /\ KnownBt(rows[r].bt) => rows'[r].bt = rows[r].bt]_vars
```
`Up'` leaves out `PowerLoss`, which rolls rows back.
- `StubBtimeIsItsBoundarys`:
`\A s \in StubIds : rows[s].ex => rows[s].bt \in {0, Btime(rows[s].bobj)}`.
- `RootBtimeIsTheRoots`: `dbRootBt \in {0, dbRootOf}` (the `UpsertRoot`
  and `RefreshRoot` sites: a dummy in the root row, which would refuse a
  later start of the same backing).
- `KnownRootBtimeKept`, an action property: a root row written from the same
  root keeps a known btime,
  ```
  [][(KnownBt(dbRootBt) /\ dbRootOf' = dbRootOf) => dbRootBt' = dbRootBt]_vars
  ```
  `Wipe` (0) and `StartRefused` (another root, after `SwapRootBt = "other"`)
  change `dbRootOf`, so they are out of it; `Start` and `RefreshRoot` on the
  same root are in it. That reading of `StartRefused` needs
  `SwapRootBt = "other"` (a refused start then always meets another `rootBt`),
  so the property is listed only in the root configurations, which set it. It
  names the site of C9b and C9e, where `HandlesResolveToTheirObject` shows only
  the consequence, at the next start after a swap.
- `RecordedOutcomeAgrees` (the recorder's site, C8): for every file row
  and every object a probe may reach, the outcome the recorder writes is
  the one dcfs decides,
  ```text
  \A r \in FileRowIds(rows), x \in Objs : BtOutcome(TracedKnown(rows[r].bt), TracedKnown(Btime(x)), rows[r].bt, Btime(x)) = BtOutcome(KnownBt(rows[r].bt), KnownBt(Btime(x)), rows[r].bt, Btime(x))
  ```
  It is listed in `MC_ident_btime.cfg` and the drop configurations.
  It checks the recorder's rule, not the `Key` and `Probe` encoding: the model
  has no wire format, and the red test T22 checks that `Key` is recorded.

The draft's `RowBtimeIsItsObjects` ("`bt` is 0 or its object's `Btime`")
is dropped: zeroing cannot violate it, and the dummy it would catch is
caught at its sites by `LiveRowMatches` and `ServedWhileLive`.

### 3.4 Configurations

| Configuration | What | Expected |
|---|---|---|
| `MC_ident_btime_drop.cfg` | `MC_ident_btime.cfg`'s bounds with `Evidence <- AllEvidence` and `BtimeMayDrop = TRUE`, plus `LiveRowMatches`, `CompareAgrees`, `RecordedOutcomeAgrees` and the property `KnownBtimeKept` | every invariant and property holds (S0a: 183,493 distinct states) |
| `MC_ident_stubs_btime_drop.cfg` | `MC_ident_stubs.cfg` with `BtimeMayDrop = TRUE`, plus `StubBtimeIsItsBoundarys`, and `MaxPowerLosses = 0` (see Appendix A) | holds (S0a: 226,283 distinct states) |
| `MC_ident_net_root_btime.cfg` | `limitations/ident_net_same_identity.cfg`'s bounds with `Evidence = {"handle_gen", "btime"}` and `SwapRootBt = "other"`, plus `RootBtimeIsTheRoots` | `HandlesResolveToTheirObject` holds: the start refuses the swapped backing by its root's btime (S0a: 1,123 distinct states) |
| `MC_ident_net_root_btime_drop.cfg` | `MC_ident_net_root_btime.cfg` with `BtimeMayDrop = TRUE` (so the root probes drop before the swap, `RootSeen`), plus `KnownRootBtimeKept` | `HandlesResolveToTheirObject`, `RootBtimeIsTheRoots` and `KnownRootBtimeKept` hold: a start or `RefreshRoot` before the swap that drops keeps the root row's btime, and the start after the swap, which reports, refuses (S0a: 2,377 distinct states) |
| `MC_ident_btime.cfg` | gains `LiveRowMatches`, `CompareAgrees` and `RecordedOutcomeAgrees` | holds |
| `limitations/ident_btime_only_drop.cfg` (`IDENT_LIMITATIONS`) | `MC_ident_btime.cfg` (btime the only evidence) with `BtimeMayDrop = TRUE` | `Invariant ReuseDetected is violated`: o1's first probe drops, so its row has `bt = 0`; o1 is unlinked and o3 created on inode number 1 behind dcfs's back; the next `Lookup` matches the row. The class of `limitations/ident_no_generations`: where btime is the only evidence, a btime the backing did not report tells nothing |
| every existing identity configuration | gains `BtimeMayDrop = FALSE`, `ZeroBt = 0`, `BtimeBugs = {}`, `SwapRootBt = "same"` | holds as today; S0a records each one's state count before and after (`Relink`, `RefreshRoot` and `Refuse`'s rewrite of an existing stub are new behaviour in every configuration, and `Refresh` adds states under `BugSkipVerify`), and runs every existing known-bug cell again to show its message unchanged |

**The root probe after the swap.** `RootSeen` does not drop after the
swap. A start whose root probe omits btime after the swap has the
evidence of `limitations/ident_net_same_identity` (the same root handle,
`NfsEvidence`: nothing tells the two roots apart), and accepts the
swapped backing whatever dcfs does with btime; that limitation already
records the class, so no limitation of its own is added. Letting
`RootSeen` drop then would make `MC_ident_net_root_btime_drop.cfg` fail
in the fixed spec by a shorter trace (Lookup `a`, `NfsTake`, `Stop`,
`Swap`, a `Start` whose probe omits btime: o1's handle resolves to o4)
than the `"root_overwrite"` one, so C9b's cell would not show C9b.

The known-bug cells, one per case, are in section 5. As the existing
ones do, each `known_bugs/<cell>.cfg` lists only the property it names,
each `known_bugs/<cell>.tla` EXTENDS `MCident` with a header comment, and
each goes in `IDENT_KNOWN_BUGS` in `formal/BUILD.bazel` with its expected
message.

### 3.5 The trace spec

What the trace spec sees today: an ident line carries no btime value and no
known flag. `T_IdResolve` reads only the comparison outcomes (`"same"`,
`"other"`, `"unknown"`) that the recorder's `IdentityResolved` computes, and
`RowSide` and `FoundSide` turn them into abstract identities; `IdentTrace.tla`
keeps no btime state. So C8 (the recorder treats a known epoch as unknown, in
`IdentityResolved`'s
`row_btime = check.row_btime_sec != 0 || check.row_btime_nsec != 0` and in
`Key`) is a gap in the C++ that computes the outcomes and keys, not in the trace
spec: a resolve line with `"bt":"other"` is valid today, and a fixed recorder
writes the same strings. The probe's key that S2 changes (`Key`, `KeyOf`) is
read by `formal/Trace.tla` (the `dcfs.tla` trace, whose keys are opaque strings,
so it needs no change), not by `IdentTrace.tla`. The C8 evidence is therefore
unit tests of the recorder (T21, T22, T28 in section 4) and a model cell of
the recorder's rule (section 3.2, "The recorder's reading"), and the trace
spec gains no flag for C8.

R5 extends `formal/IdentTrace.tla` with the one thing it lacks for the
model's `Refresh`, a btime state and a step that constrains it:

- **The row's btime, on every ident line.** `IdentLine` reads the row at
  each line (`HasRow`, for `"st":{"row":...}`); it also writes
  `"st":{..., "bt":"known"}` or `"unknown"` (NULL is unknown, a stored 0
  known, after S4). `IdentTrace.tla` gains a variable `rowBt`, set from
  each line's `st.bt` (left free on a line without it, so today's logs
  stay valid).
- **`T_IdRefresh`**, the step for the model's `Refresh` and
  `RefreshRoot`, from a new ident line `"refresh"`: `~stale`, `row`, and
  `rowBt = "known" => E.st.bt = "known"`: `KnownBtimeKept` (R2) in trace
  form, between the line before and the refresh. A reply line (`T_IdReply`,
  which follows any `Upsert` or `ReinstateInode` of the nodeid) and a run
  line (`T_IdRun`, a start after a power loss rolls rows back) set
  `rowBt` without the constraint, as `KnownBtimeKept` leaves out
  `PowerLoss` and the model's `Relink` writes a new row **(unverified
  that no other writer changes a row's btime between two lines of its
  nodeid without a line of its own; `MarkAttrsUnknown` does not write
  btime)**.
- **Where the line comes from.** A committed attribute write is reported
  when its event fires, right after the write's own transaction commits,
  by each caller of `WriteAttrs`, since `WriteAttrs` runs inside the
  caller's transaction (which may still roll back) and is not reached
  when a write is skipped. On the listing and resolve paths that
  transaction is nested in the outer populate or `ResolveName` one, so
  the line can be recorded before the outer transaction commits;
  the early line cannot hide a lost birth time. If the outer transaction
  then rolls back, a later refresh line can at worst be falsely
  rejected by `T_IdRefresh`, and only when the backing stops reporting a
  birth time it reported before (a refresh keeps a row's known birth
  time or sets an unknown one, never the reverse):
  - `FillAttrs` (behind `RefreshAttrs` and `RefreshAttrsFromFd`) and
    `FillHeldAttrs` already emit `AttrsFilled(ctx, id, recorded)` after
    their own commit; `FillHeldAttrs` also emits it with `recorded == false`
    for a missing row and for its `SameAttrs` skip, and both for a
    `CanFill` refusal. The recorder writes the ident `"refresh"` line
    when `recorded` is true; a skipped write changes no row, so it has no
    line.
  - `ReconcileAttrs` already emits `OutOfBandChange` after its own
    transaction's commit ("Not a step of the model") -- on the listing
    and resolve paths inside the outer populate or `ResolveName`
    transaction, before it commits; the recorder writes the line there
    too.
  - `RecordNewLink` writes the link source's attributes inside its own
    transaction and emits neither; it gains a new event, `AttrsWritten`,
    after that commit, when it owned the source.

  The first revision placed one new event in `WriteAttrs` and said that
  `AttrsFilled` came only from `FillAttrs`; both were wrong (the second
  review's AttrsFilled finding): `FillHeldAttrs` emits it itself, and an
  event inside `WriteAttrs` could neither wait for the commit nor report
  a skipped write.
- **A synthetic trace test** of the step, hand-written as the lane
  containment traces are (`formal/trace_tests/testdata/lane_*.log`):
  `ident_refresh_lost_btime`, a reply whose row's btime is known, then a
  `"refresh"` line whose row's btime is unknown, rejected at
  `"ev":"refresh"`. It tests the spec, not today's code (which writes no
  refresh line), and is no case's evidence.

## 4. Tests that fail first

"Env" is the cheapest environment that exercises the production path;
every one runs in a QEMU guest
([tests in QEMU](/docs/rules/style/tests-in-qemu.md)). Tests that read
the btime columns assert through SQL (`btime_s IS NULL`), so they compile
against today's `CachedAttr` and fail on its behaviour. The fault tests
use `//dcfs:backing_fault_test`'s `--wrap=statx` with a new `FaultState`
field (e.g. `poison_btime`: bit clear, a nonzero dummy; or a given
reported value), reset in `TearDown`.

| Test | Case | Req | Production path | Env | Fails today because | Mutation it must kill |
|---|---|---|---|---|---|---|
| T1 `UpsertIgnoresAnUnreportedBirthTime` | C1a | B1, B2 | P2-P4: `cache::UpsertInode` poisoned, then reported | `//dcfs:metadata_cache_test` | the dummy is stored, so the reported upsert gets `created == true` | `BindAttrs` reading the raw field |
| T2 `PoisonedProbeDoesNotStaleALiveObject` | C1b | B2, B8 | P1-P5: a LOOKUP whose probe statx is poisoned, then `OpenNode` → `VerifyBackingIdentity` with the real statx | `//dcfs:backing_fault_test` | ESTALE | `InsertNewRow` or `UpdateMatchingRow` storing the raw field |
| T3 `ListingReconcilesARowWithAnUnknownBirthTime` | C1c | B8 | P3 in `RecordChild`: a directory row, valid, with btime unknown (set through SQL), an out-of-band mtime change in it, then a listing of its parent; asserts that a negative dentry inside it is gone (`ForgetNegativeDentries`, which `ReconcileAttrs` calls) | `//dcfs:backing_test` | the raw compare calls 0 and the reply's btime different, so `ReconcileAttrs` is skipped and the negative dentry survives | `RecordChild` comparing raw values |
| T4 `PoisonedListingDoesNotStaleALiveObject` | C1c | B2, B8 | P1-P5: a listing whose child statx is poisoned, then `OpenNode` of the child | `//dcfs:backing_fault_test` | ESTALE (the listing's `UpsertInode` stored the dummy) | `RecordChild` or `UpdateMatchingRow` reading the raw field |
| T5 `UpsertKeepsAKnownBirthTimeOnOmission` | C2a | B4 | P3-P4: `cache::UpsertInode` reported, then without btime | `//dcfs:metadata_cache_test` | 0 is written over it | the keep rule dropped from `kAttrAssignments` |
| T6 `UpdateAttrKeepsAKnownBirthTime` | C2b | B4 | P4: `cache::UpdateAttr` without btime on a row that knows one | `//dcfs:metadata_cache_test` | 0 is written over it | the keep rule dropped from `kAttrAssignments` (T5, T6 and T23 each kill it) |
| T7 `SameAttrsIgnoresAnOmittedBirthTime` | C2b | B4 | P5: `SameAttrs` of a row with a known btime and a reply without one (the held fill's skip, `FillHeldAttrs`) | `//dcfs:metadata_cache_test` | `WithStatx` copies 0, so "not the same" and the fill writes 0 | `WithStatx` copying an unknown btime |
| T8 `UpsertTellsAnEpochZeroBirthTimeFromAnother` | C3 | B1, B8 | P3: `cache::UpsertInode` with a known btime of 0, then one with the same inode number, handle and generation and another known btime | `//dcfs:metadata_cache_test` | `created == false`: the stored 0 is not compared | the nonzero test left in `FindMatchingRows` |
| T9 `VerifyTellsAnEpochZeroBirthTimeFromAnother` | C3 | B1, B8 | P3: a probe reporting a known 0, then a reopen whose identity statx reports another known btime | `//dcfs:backing_fault_test` | served: 0 is treated as unknown | the nonzero test left in `VerifyBackingIdentity` |
| T10 `PoisonedRefreshDoesNotStaleALiveObject` | C4 | B2 | P1-P5: a GETATTR whose `StatNode` statx is poisoned (`RefreshAttrs` → `WriteAttrs`), then `OpenNode` | `//dcfs:backing_fault_test` | ESTALE | `UpdateAttr` storing the raw field |
| T11 `UpdateAttrIgnoresAnUnreportedBirthTime` | C4 | B2 | P4: `cache::UpdateAttr` poisoned | `//dcfs:metadata_cache_test` | the dummy is stored | `UpdateAttr` storing the raw field |
| T12 `SameAttrsIgnoresAnUnreportedBirthTime` | C4 | B2 | P5: `SameAttrs` of a row with a known btime and a poisoned reply | `//dcfs:metadata_cache_test` | "not the same", so the held fill writes the dummy | `WithStatx` reading the raw field |
| T13 `SetRefusedIgnoresAnUnreportedBirthTime` | C5a | B2, B11 | P4: `cache::SetRefused` with a poisoned root statx, new and existing stub | `//dcfs:metadata_cache_test` | the dummy is stored | `SetRefused` binding the raw field |
| T14 `SetRefusedStoresNullForAnUnknownBirthTime` | C5b | B11 | P4: `cache::SetRefused` with a statx without btime; `stubs.btime_s IS NULL` | `//dcfs:metadata_cache_test` | 0 is stored (NOT NULL) | the stubs columns left NOT NULL, or 0 bound for unknown |
| T15 `SetRefusedOverwritesAnotherRootsBirthTime` | C5c | B11 | P4: `cache::SetRefused` with a known btime, then without one; NULL | `//dcfs:metadata_cache_test` | 0 is stored: red today only through C5b; after S2 it guards against C5c | the keep rule put into `kSqlUpdateStubAttr` |
| T16 `V6RowWithZeroBirthTimeReadsUnknown` | C6a | B6 | P4-P5 across `UpgradeSchema`: a v6 `inodes` row and a v6 `stubs` row with 0,0, and one with a nonzero btime | `//dcfs:migrate_test` | no v7: the 0,0 rows stay 0,0 | the migration dropped, or 0 mapped to a known epoch |
| T17 `UpsertStoresNullForAnUnreportedBirthTime` | C6b | B3 | P4: `cache::UpsertInode` with a statx without the bit, field 0 (B3's unsupported side, before 25.40) | `//dcfs:metadata_cache_test` | 0 is stored | `BindAttrs` binding 0 for unknown |
| T18 `AttributesCurrentWithAnUnknownBirthTimeAreLegal` | C6a | B10 | P5: the invariant checker on a valid row whose btime is NULL | `//dcfs:dir_cache_fs_test` (beside `ExpectViolation`, `TamperBookkeeping`) | `kAttrMissing` reports it (`kTriState`) | btime left in `kAttrMissing` |
| T19 `HalfABirthTimeSeconds` and `HalfABirthTimeNanoseconds` | C6a | B10 | P5: the checker on a row with `btime_s` NULL and `btime_ns` not | `//dcfs:dir_cache_fs_test` | reported as a missing attribute, not as half a btime **(unverified: what `ExpectViolation` matches on)** | the both-or-neither check missing |
| T20 `StartRefusesARootWithAnotherBirthTime` | C7 | B8 | P3: the root check (moved out of `dcfs/main.cc` by S7's first commit) with the same inode number, generation and handle and another known btime | `//dcfs:backing_test` | "same": the check ignores btime | the check without `BtimesAgree` |
| T21 `ProbeCarriesNoUnreportedBirthTime` | C8 | B9 | P6: `ProbeOf` on a poisoned statx, observed as `events::Probe` | `//dcfs:backing_fault_test` **(unverified: the seam that observes `events::Probe` there)** | the probe carries the dummy (asserted today as "btime 0", after S2 as "unknown") | `ProbeOf` reading the raw field |
| T22 `KeyTellsAnUnknownBirthTimeFromEpochZero` | C8 | B9 | P6: the recorder's key of a row with NULL btime and of one with 0,0 | `//dcfs/testonly:trace_recorder_test` **(unverified: whether it reaches `KeyOf`; otherwise through a recorded `lookup` line's key)** | the keys are equal | `Key` or the row reads turning NULL into 0 |
| T23 `UpsertRootKeepsOnlyAReportedBirthTime` | C9a, C9b | B2, B4 | P4: `cache::UpsertRoot` poisoned (NULL), reported, then without btime (kept) | `//dcfs:metadata_cache_test` | the dummy, then 0, is stored | `UpsertRoot` binding the raw field; the keep rule dropped |
| T24 `ReinstateInodeIgnoresAnUnreportedBirthTime` | C9c | B2 | P4: `cache::ReinstateInode` with a poisoned statx | `//dcfs:metadata_cache_test` | the dummy is stored | `ReinstateInode` binding the raw field |
| T25 `SameAttrsLearnsAReportedBirthTime` | guard | B4 | P5: `SameAttrs` of a row with btime unknown and a reply with one | `//dcfs:metadata_cache_test` | passes today (a guard: the held fill must still learn a btime once `WithStatx` keeps) | `WithStatx` keeping the row's btime when the reply has one |
| T26 `StatxBirthTimeMatchesTheBacking` | C10 | B3, B5, B7 | P1-P7 through FUSE_STATX | a `//test/qemu` guest test on ext4 (256-byte inodes), ext4 made with `-I 128` (no btime), btrfs and xfs; with 25.40 | dcfs never reports `STATX_BTIME` | the statx op setting `STATX_BTIME` always, or serving a raw field |
| T27 `RootRefreshKeepsOnlyAReportedBirthTime` | C9d, C9e | B2, B4 | P1-P4: GETATTR of `/` (`RefreshAttrs` of `cache::kRootInode`, through `OpenRoot`, no `VerifyBackingIdentity`) with a reported btime, then poisoned, then without btime; after each, the root row's `btime_s`, `btime_ns` (through SQL) are the reported one | `//dcfs:backing_fault_test` | the dummy, then 0, is stored in the root row | `UpdateAttr` storing the raw field; the keep rule dropped from `kAttrAssignments` |
| T28 `IdentityResolvedTellsAnEpochZeroRowFromAnother` | C8 | B9 | P6: a reopen of a row whose btime is a known 0 (`btime_s = 0`, `btime_ns = 0`, set through SQL; distinct from NULL once S4 has run), whose identity statx reports another known btime; asserts the recorded resolve line's `"bt"` is `"other"` | a test that records ident lines under the statx fault seam **(unverified: which target links the recorder and `--wrap=statx`; otherwise `//dcfs/testonly:trace_recorder_test` on a constructed `events::IdentityCheck`, which can only be written once S2 adds `row_btime_known`, so not red first)** | `IdentityResolved` writes `"unknown"` (and the reopen is served: C3) | `IdentityResolved` reading a 0 btime as unknown |

T26's cases: statx through `/mnt` equals statx of the same path in `/src`
(mask bit and value) for a new file, a renamed file, a file renamed over
another, a `cp` of it and a hard link to it, on each filesystem. Only the
ext4 `-I 128` filesystem covers B3's unsupported side through the kernel
**(unverified that the guest's mke2fs accepts `-I 128` without
`-O ^metadata_csum`, or whether it needs more)**; T17 covers it before
25.40.

## 5. The cases

One row per case (R7). "Cell" is the known-bug configuration
`formal/known_bugs/<cell>.cfg`: the base configuration of section 3.4 it
copies, the `BtimeBugs` member it sets (the rest of today's behaviour
stays fixed), and the message it goes in `IDENT_KNOWN_BUGS` with. S0a
ran every cell (2026-11-04): each fails as named, by the trace this table
gives, and `formal/README.md` ("Known bugs and limitations") gives each
counterexample. "Red" is the test of section 4 that fails
on today's code; it is the first commit of the fix slice named after it
(R8). "Fix" is the slice of section 6; every fix comes after S0a. Base
configurations: "drop" is
`MC_ident_btime_drop.cfg`, "stubs drop" `MC_ident_stubs_btime_drop.cfg`,
"btime" `MC_ident_btime.cfg`, "root" `MC_ident_net_root_btime.cfg`, "root
drop" `MC_ident_net_root_btime_drop.cfg`.

| Case | What goes wrong today | Cell: base, member, expected message | Red | Fix |
|---|---|---|---|---|
| C1a | A dummy copied while `STATX_BTIME` is clear; `FindMatchingRows` then calls the live object's row another object's, and `UpsertInode` makes a new row | `ident_btime_unmasked_match`: drop, `"upsert_raw"`, `Invariant LiveRowMatches is violated` | T1 (S2) | S2 |
| C1b | The same dummy; `VerifyBackingIdentity` then replies ESTALE for the live object | `ident_btime_unmasked_verify`: drop, `"upsert_raw"`, `Invariant ServedWhileLive is violated` | T2 (S2) | S2 |
| C1c | `RecordChild` compares raw fields: a poisoned or unknown side reads as different, and `ReconcileAttrs` is skipped. Separately, the listing's `UpsertInode` stores the dummy (`BindAttrs`, not the compare), then C1b's loss | the compare: `ident_record_child_raw`: drop, `"record_child_raw"`, `Invariant CompareAgrees is violated`. The stored dummy: `ident_btime_unmasked_kept`: drop, `"upsert_raw"`, `Action property KnownBtimeKept is violated` (the model's `Lookup` is the READDIRPLUS entry too; `CompareAgrees` cannot fail for it, section 3.3) | T3 (the compare), T4 (the stored dummy) (S2) | S2 |
| C2a | A probe without btime overwrites the row's known btime (`UpsertInode`'s match) | `ident_btime_overwrite`: drop, `"upsert_overwrite"`, `Action property KnownBtimeKept is violated` | T5 (S2) | S2 |
| C2b | An attribute statx without btime overwrites it (`UpdateAttr`, and `SameAttrs` calling the rows different) | `ident_refresh_overwrite`: drop, `"refresh_overwrite"`, `Action property KnownBtimeKept is violated` | T6, T7 (S2) | S2 |
| C3 | A known epoch-0 btime is treated as unknown, so it tells no object from another | `ident_btime_zero_unknown`: btime with `ZeroBt = 1` (o1's), `"zero_unknown"`, `Invariant ReuseDetected is violated` (o1 unlinked, o3 on inode number 1, the row matches) | T8, T9 (S2) | S2 |
| C4 | `UpdateAttr` (`Refresh`, every `WriteAttrs` caller on a file row) stores a dummy; the next reopen replies ESTALE | `ident_refresh_unmasked`: drop, `"refresh_raw"`, `Invariant ServedWhileLive is violated` | T10, T11, T12 (S2) | S2 |
| C5a | `SetRefused` stores a dummy in the stub | `ident_stub_unmasked`: stubs drop, `"stub_raw"`, `Invariant StubBtimeIsItsBoundarys is violated` | T13 (S2) | S2 |
| C5b | `SetRefused` stores 0 for unknown (the columns are NOT NULL) | `ident_stub_unknown_as_zero`: stubs drop with `ZeroBt = 6` (no object's), `"unknown_as_zero"`, `Invariant StubBtimeIsItsBoundarys is violated` | T14 (S4) | S4 |
| C5c | A fix that kept a stub's btime would keep another root's when the filesystem mounted there changes (not today's code: a guard against a wrong fix) | `ident_stub_kept`: stubs drop, `"stub_keep"`, `Invariant StubBtimeIsItsBoundarys is violated` (the stubs bounds remount: refuse `a` for m1, `OobUnlink(a)`, `OobRename(b, a)` puts m2 there, refuse `a` omitted) | T15 (S4; red today only through C5b) | S4 |
| C6a | Unknown is stored as 0, so v6 rows, and under v7 any row, read as a known epoch once 0 is real; the checker counts a NULL btime missing | `ident_unknown_as_zero`: drop with `ZeroBt = 6`, `"unknown_as_zero"`, `Invariant ServedWhileLive is violated` | T16, T18, T19 (S4) | S4 |
| C6b | Writers bind 0 for an unreported btime (B3's unsupported side) | the same cell as C6a: the model cannot tell a read of the stored 0 from its write | T17 (S4) | S4 |
| C7 | The start's root check ignores btime, so a backing swapped in with the same root inode number, generation and handle is accepted | `ident_root_no_btime`: root, `"root_no_btime"`, `Invariant HandlesResolveToTheirObject is violated` | T20 (S7) | S7 |
| C8 | The recorder cannot tell a known epoch from unknown (`Key`, `Probe`, `IdentityCheck`'s row side, `IdentityResolved`'s `"bt"` outcome) | `ident_trace_zero_unknown`: btime with `ZeroBt = 1` (o1's), `"trace_zero_unknown"`, `Invariant RecordedOutcomeAgrees is violated` (o1's row holds the epoch; against o2 dcfs decides `"other"` and the recorder writes `"unknown"`). The cell checks the recorder's rule, stated as an operator (section 3.2), since the trace specs take the recorder's outcomes and keys as given (section 3.5); the C++ is the red tests' | T21, T22, T28 (S2) | S2 |
| C9a | `UpsertRoot` stores a dummy in the root row | `ident_root_unmasked`: root drop, `"root_raw"`, `Invariant RootBtimeIsTheRoots is violated` | T23 (S2) | S2 |
| C9b | `UpsertRoot` overwrites the root's known btime on omission, losing the F6 evidence for the next start | `ident_root_overwrite`: root drop, `"root_overwrite"`, `Invariant HandlesResolveToTheirObject is violated`: Lookup `a`, `NfsTake`, `Stop`, a `Start` whose root probe omits btime (`dbRootBt` 0), `Stop`, `Swap`, a `Start` that reports the other root's btime and agrees with 0; o1's handle resolves to o4. `Stop` has no bound, so no crash bound is needed | T23 (S2) | S2 |
| C9c | `ReinstateInode` (LINK of a removed record) stores a dummy | `ident_reinstate_unmasked`: drop, `"reinstate_raw"`, `Invariant ServedWhileLive is violated` | T24 (S2) | S2 |
| C9d | A `WriteAttrs` of the root row (`RefreshAttrs` of nodeid 1, through `OpenRoot`, no `VerifyBackingIdentity`) stores a dummy, which refuses the next start of the same backing once S7 compares btime | `ident_refresh_root_unmasked`: root drop, `"refresh_raw"`, `Invariant RootBtimeIsTheRoots is violated` | T27 (S2) | S2 |
| C9e | The same write without btime overwrites the root row's known btime (C9b's loss, by another writer) | `ident_refresh_root_overwrite`: root drop, `"refresh_overwrite"`, `Action property KnownRootBtimeKept is violated` | T27 (S2) | S2 |
| C10 | A statx through dcfs never reports `STATX_BTIME` (P7) | none in `formal/ident.tla`, which models no served attributes: 25.40 designs its cell under R7 | T26 (25.40) | S5 (25.40) |

The guard T25 belongs to no case: it passes today and keeps S2's
`WithStatx` change from losing a btime that a reply does report.

The table is consistent with sections 3, 4 and 6: every member of
`BtimeBugs` in section 3.1 is set by at least one cell (`"upsert_raw"` by
three, `"unknown_as_zero"`, `"refresh_raw"` and `"refresh_overwrite"` by
two each); every test of section 4 is in one case's row (two for T23
and T27) or is the guard; every red test is the first commit of its fix
slice in section 6, and S0a and S0b come before them all. One case has
no cell in this note: C10, whose cell is 25.40's (R8).

## 6. Slices

Each is its own small merge and names its step of section 1.1. The order
is R7's and R8's: the model slices first, each its own merge, then the
fix slices. A fix slice's first commit is its red tests, tests only,
shown failing on the unchanged code; its later commits fix them, and
test and fix land together, so no test on main asserts today's wrong
outcome. The model and the helpers come first because every fix and its
red tests depend on them.

| Fix | Its model slice | Its red tests (its first commit) | Cases |
|---|---|---|---|
| S4 | S0a | T14-T19 | C5b, C5c, C6a, C6b |
| S2 | S0a, S0b (the refresh line) | T1-T13, T21-T24, T27, T28, and the guard T25 | C1a-C1c, C2a, C2b, C3, C4, C5a, C8, C9a-C9e |
| S7 | S0a | T20, after the seam commit | C7 |
| S5 (25.40) | 25.40's | T26 | C10 |

1. **S6. Record today's divergences** (docs; R4). The rule file under
   `docs/rules/design/` that `docs/design.md`'s "behave like the backing"
   text comes from records: a statx through dcfs omits btime until 25.40;
   after 25.40, a kept btime is served after the backing stops reporting
   one (R2, section 1). `python3 -I tools/rules_gen.py --write` regenerates
   `docs/design.md`; behave-like-backing puts a user-visible divergence on
   the questions table for russ. It depends on nothing.
2. **S0a. Model** (P2-P4, P3's root check, as modelled): section 3.1-3.4
   in `formal/ident.tla` and `formal/MCident.tla`, the new
   configurations, the limitation, and every known-bug cell of section 5,
   each shown failing as named. It changes no code.
3. **S0b. Trace spec** (P6): section 3.5's `rowBt` and `T_IdRefresh`
   in `formal/IdentTrace.tla`, with the synthetic trace test
   `ident_refresh_lost_btime` in `IDENT_TRACE_TESTS` expecting its
   rejection at `"ev":"refresh"`. It precedes S2, whose recorder writes
   `"refresh"` lines and `st.bt`, which today's `TraceNext` has no step
   for. It shows no case: C8 has no trace evidence (section 3.5).
4. **S1. Decide once** (P2):
   `std::optional<struct timespec> KnownBtime(const struct statx&)` beside
   `CachedAttr` in `dcfs/metadata_cache.h`, and `BtimesAgree`, the model's
   `BtAgree`, with their own unit tests. No caller changes, so no behaviour
   changes.
5. **S4. Representation** (P4, P5), fixing C5b, C6a and C6b, with C5c's guard.
   Its first commit is T14-T19. Then schema v7 (`kSchemaVersion` 7): `inodes`
   0,0 → NULL; `stubs` rebuilt with nullable btime columns, 0,0 → NULL, with its
   triggers `dentries_unrefused` and `dentries_refused_deleted` and the stubs
   `CREATE` in `dcfs/migrate.cc`; `CachedAttr::btime` becomes `std::optional`,
   read by `DecodeAttr` and `GetStub` (NULL is `std::nullopt`, no longer 0
   through `Column<int64_t>`), `kAttrNulls` unchanged in meaning; the checker
   takes btime out of `kAttrMissing` and adds the both-or-neither check. Where a
   writer would store 0,0 it stores NULL (QD, (a)), the mapping the migration
   applies to v6 rows; a nonzero unreported value is still bound as it is until
   S2. It changes no identity outcome: every site keeps its nonzero test and
   reads 0 and NULL alike as unknown until S2. It comes before S2 (the fourth
   HIGH finding): once S2 writes NULL for an unknown btime, the checker as it is
   reports every such valid row.
6. **S2. Store, compare and trace only what was reported** (P2-P6), fixing
   C1-C4, C5a, C8 and C9a-C9e. Its first commit is T1-T13, T21-T24, T27, T28 and
   the guard T25, which passes. Then `BindAttrs` binds `KnownBtime`'s value
   (NULL when unknown); the keep rule in `kAttrAssignments`; `SetRefused`,
   `InsertNewRow` and `ReinstateInode` write the helper's value; `WithStatx`
   keeps the row's known btime when the reply has none, so `SameAttrs` agrees
   with the writers; `FindMatchingRows`, `VerifyBackingIdentity` and
   `RecordChild` use `BtimesAgree`, and the nonzero tests go. The trace in the
   same merge (it was S3; the review's second MED finding): `events::Probe`
   gains a known flag, set by `ProbeOf` from the helper; `events::IdentityCheck`
   gains `row_btime_known`, and `found_btime_known` becomes P2's decision; `Key`
   encodes unknown apart from 0, and the recorder's row reads and
   `IdentityResolved` read the flags; `IdentLine` writes `st.bt`; the recorder
   writes the `"refresh"` line on `AttrsFilled` with `recorded` and on
   `OutOfBandChange`, and `RecordNewLink` emits the new `AttrsWritten` after its
   commit (section 3.5). They merge together because S2 alone would make the
   recorder (0 is unknown) mis-trace every known epoch, and the replay reject
   correct runs. Also: the btime line of identity-match ("known" is reported
   with `STATX_BTIME`, the epoch included) and the comments in
   `FindMatchingRows` and `IdentityCheck` that say "0 is unknown", regenerated
   with `rules_gen`.
7. **S7. The root check compares btime** (P3), fixing C7. Its first
   commit is the seam: the check moves out of `dcfs/main.cc` into a
   function in `dcfs/backing.cc` (beside `ProbeRoot`), and `RootIdentity`
   carries `ProbeRoot`'s known btime, unused, with no behaviour change
   (`test/qemu/guest/lifecycle.sh`'s `other-source-dir-refused` still
   passes). Its second is T20, failing. Then the function uses
   `BtimesAgree`. After S1 and S0a.
8. **S5. Serve** (P7), fixing C10: step 25.40, not part of F226. Its
    first task is to check that the pinned libfuse 3.18.2 build defines
    `HAVE_STATX` (without it `_do_statx` and `fuse_reply_statx` are not
    compiled, and every statx gets ENOSYS) and to re-read 3.18.2's
    `_do_statx` and `fuse_reply_statx` (its copy of `struct statx` into
    `fuse_statx_out.stat`). Then the `statx` op, `fuse_reply_statx` with
    `STATX_BTIME` from the row's known btime, and the GETATTR fallback,
    with its own model cell and red test (T26) under R7.

## 7. Questions for Main

**QA. How a red-test slice merges.** Answered by R8: a red test is the
first commit of its fix slice, shown failing on the unchanged code, and
lands with its fix, so no test on main asserts today's wrong outcome and
a red test on main blocks nothing
([broken main blocks merges](/docs/rules/process/broken-main-blocks-merges.md)).
A case whose fix is deferred (C10) is recorded by its model cell. Two tests
still fit it less well: T25 is a guard that passes in the red commit, and
T28, if it has to fall back to a constructed `events::IdentityCheck`, can
only be written once S2 adds the field, so it cannot fail on the
unchanged code (section 4); S2's report says which form T28 took.

**QB. The root check in F332 or a row of its own.** C7 is the same rule
(identity-match) at a fourth site, and B8 asks every compare to agree; its
model is three variables (one a ghost), a constant, `RootSeen` and one
action, `RefreshRoot` (section 3.2), its seam one function (S7's first
commit), its fix one call. A row of its own would carry the same slice.
Answered by R9: it may be a row of its own; this note keeps it as S7,
after S2.

**QC. C8 without a model cell.** Answered by R10: C8 gets a cell. C8's
gap is in the recorder's C++ (`Key`, `IdentityResolved`), which computes
the keys and the comparison outcomes that `formal/Trace.tla` and
`formal/IdentTrace.tla` take as given, so neither trace spec can show it
(section 3.5). The cell `ident_trace_zero_unknown` states the recorder's
rule in `formal/ident.tla` instead, as an operator beside `KnownBt`
(section 3.2, "The recorder's reading"), with the invariant
`RecordedOutcomeAgrees` (section 3.3): it shows the rule's gap, and the
recorder's unit tests (T21, T22, T28) show the C++ follows the rule.

**QD. 0,0 rows written between S4 and S2** (the second review's
suspect). From S4 to S2 the writers still bind the raw field, so a v7
database made in that window stores 0,0 for every unreported btime,
which reads as a known epoch once S2 lands. Options: (a) S4's writers
bind NULL where they bind 0,0 today, invisible to identity (every site
still reads both as unknown until S2), which moves C5b and C6b, with
C5c's guard, and T14, T15 and T17, from S2 to S4; (b) no change: by R1
dcfs never ran in production, every test makes its own database, and a
developer's database from the window is deleted (always safe).
Recommendation: (b). Answered by Brooks (product), 2026-11-05, to whom Main
passed it: (a), and this note now says (a). Schema v7 was not on main
(`kSchemaVersion` 6 at the ruling), so with (a) no v7 row ever stores 0,0 for an
unreported btime: NULL means unknown from v7's first row, and no safety rests on
deleting a database that any run between S4 and S2, a trial's included, could
have made in the window. A v8 migration in S2 would be cheaper but leaves v7
with two meanings of 0,0. Every site reads 0 and NULL alike as unknown until S2,
so the move changes no identity outcome. The ruling covers 0,0 only: a nonzero
unreported value (the poisoned tests' dummy) stays S2's.

## Appendix A. Review disposition

### The first review

The Opus review of the draft (2026-11-02), finding by finding, in its
order; then the parts of the fix-round brief that were not findings.

| Finding | Disposition | Where |
|---|---|---|
| HIGH §3: the known-bug cell compares the dummy, which the code does not | Changed: `Seen(o)` splits the probe result into `bt` (read by matching) and `raw` (read only by a writer or compare under a `"..._raw"` member), so a poisoned probe matches its row and the loss comes at the next probe or reopen | 3.2, "The probe result, split"; 5, C1a-C1c |
| HIGH §3: `MC_ident_btime_drop.cfg` fails in the fixed spec with btime the only evidence | Changed: the drop configuration uses `AllEvidence`, and the btime-only case is `limitations/ident_btime_only_drop.cfg`, expecting `ReuseDetected` violated | 3.4 |
| HIGH §3: `RowBtimeIsItsObjects` cannot be violated by zeroing | Changed: dropped; zeroing is caught by the action property `KnownBtimeKept` (the review's second option, chosen over a ghost `reported[r]` because it needs no new variable and states R2 directly), the dummy by `LiveRowMatches` and `ServedWhileLive`; the review's `ReuseDetected` fallback became C3's cell on `MC_ident_btime.cfg` | 3.3; 5, C2a, C2b, C3 |
| HIGH §5 S2/S4: S2 cannot land before the checker change | Changed: S4 (v7, the checker's both-or-neither check, the stubs rebuild) comes before S2 and preserves behaviour; "only if Q1 picks NULL" and "needs no schema change" are gone | 6, S4 and S2 |
| MED §2-§6: places to rewrite under NULL | Changed, each: B1, B6, T16 (was T7, now red), the rulings in place of Q1/Q6, `ZeroBt` for the one-to-one mapping, the stubs rebuild with its triggers and `CREATE`, the readers (`DecodeAttr`, `GetStub`, `kAttrNulls`, `FindMatchingRows`' nonzero test), `CachedAttr::btime` as `std::optional`, `WithStatx` keeping, `COALESCE(?, btime_s)`, and the identity-match and comment wording | 2; 3.1; 4, T16; 6, S4, S2 |
| MED §2 B9 / T6 / S3: the trace cannot express a known epoch; T6's reason is backwards | Changed: flags on `Probe`, on `IdentityCheck`'s row side and in `Key`; S3 merged into S2, with the reason; T6 restated as T21 (the probe's btime on a poisoned statx) | 2, B9; 3.5; 4, T21, T22; 6, S2 |
| MED §3 / Q5(b): no trace plan for `Refresh` | Changed: a new ident line `"refresh"` emitted once in `WriteAttrs` and the step `T_IdRefresh`; a new event rather than `AttrsFilled`, which only `FillAttrs` emits; the five callers named, and `Refresh` stated as the object of an identity-verified descriptor | 3.2, `Refresh`; 3.5 |
| MED §3: nondeterminism reaches `Resolve`; callers missing | Changed: `Resolve` stays deterministic on `IdentOf`; `Seen` serves `Lookup`, `Create`, `ProbeStat` and `ProbeRead`'s `Record`, `DotLookup`, `Refuse`, `Refresh`, `Relink` and the root probe; a drop at verify time is noted harmless | 3.2, "Who probes" |
| MED §2 B4 / Q2: "keep in every P4 writer" is too wide | Changed, with two differences from the suggestion, each argued in 1.1: `SetRefused` overwrites, `ReinstateInode` writes the helper's value (an INSERT, with no stored row to keep), but `UpsertRoot` keeps, because the root check establishes the root as `FindMatchingRows` does a row; so the keep rule is exactly `kAttrAssignments`' three users and no split is needed unless Main rules `UpsertRoot` overwrites. A correction to the scenario: `SetRefused`'s update is `kSqlUpdateStubAttr`, built from `kAttrValues`, so a COALESCE in `kAttrAssignments` would not reach it | 1.1, "P4, writer by writer"; 2, B4, B11 |
| MED §0 / P3 / B8: the start's root check ignores btime | Changed: listed in 0, P3 and B8; case C7 with its cell, its seam (S7r, the check out of `dcfs/main.cc`) and red test T20, fixed by S7; kept in F332 rather than a followups row, for the reason in QB | 0; 1.1; 2, B8; 5, C7; 6, S7r, S7; 7, QB |
| MED §1 / B7 / Q2: the keep rule contradicts "exactly when the backing did" | Changed: the intent and B7 say "the row's known btime, kept from the backing's last report"; the difference, and the kernel's own `FUSE_I_BTIME`, are in section 1, and S6 records it in `docs/design.md` | 1; 2, B7; 6, S6 |
| MED §4: requirements left untested | Changed: `SameAttrs`/`WithStatx` both ways (T7, T12, T25), `SetRefused` (T13-T15), `UpsertRoot` (T23), `ReinstateInode` (T24), B3 before 25.40 (T17), the checker (T18, T19), the root check (T20). T6's mutation stays against `kAttrAssignments`: with `UpsertRoot` keeping, the fragment is shared by three statements that all keep, and T5, T6 and T23 each kill it | 4 |
| LOW §4 T5: the unverified question can be answered | Changed: T3, a `backing_test` on a valid directory row with btime unknown and an out-of-band mtime change, asserting that the negative dentry inside is gone | 4, T3 |
| LOW §5 S5: `HAVE_STATX` and 3.18.2 unread | Changed: S5's first task | 6, S5 |
| MED (suspect) §0 / B1: NFS may set the bit with 0 | Verified real (`nfs_getattr`, `_nfs4_server_capabilities`, `nfsd4_encode_fattr4`); neither a divergence record nor a guard: dcfs follows the backing, which reports a known 0 consistently per object, and a guard could not tell that 0 from a real epoch; the residual risk is named | 0, "NFS reports a known btime of 0" |
| Brief: a table of cases, cells, red tests and fixing slices (russ) | Added, with C1a-C1c (three sites), C2a-C2b (omission), C3 (epoch 0), C4 (Refresh), C5a-C5c (stubs), and the cases the review or the rewrite adds: C6a-C6b (representation), C7 (root check), C8 (trace), C9a-C9c (`UpsertRoot`, `ReinstateInode`), C10 (serving, 25.40) | 5 |
| Brief: every fix after its model cell and its red test | Changed: S0a and S0b first, then S4r → S4, S2r → S2, S7r → S7; the order table in 6 | 6 |
| Brief: cite the kernel by path and function | Changed: every kernel cite is a path and a function, the line numbers gone | 0; 1.1 |
| Brief: the C5c case cannot be red on today's code | Recorded: today `SetRefused` overwrites, which is right; T15 is red today only through C5b (0 for NULL) and after S2 guards against a keep rule put in `kSqlUpdateStubAttr`; its cell shows the gap in the model | 5, C5c |
| Brief: C10 has no cell in `formal/ident.tla` | Recorded: the identity model has no served attributes; 25.40 designs its cell under R7 before S5's fix | 5, C10 |

### The second review

The second Opus review, of the revision above (2026-11-02), finding by
finding, in its order; then the parts of its other checks that the fix
round's brief named. Each finding was checked against the code and the
model before it was disposed of; all of them held.

| Finding | Disposition | Where |
|---|---|---|
| HIGH §5 C9b / §3.4 root: with `BtimeMayDrop`, the start's root probe can drop after the swap, `BtAgree(dbRootBt, 0)` holds, and the fixed spec fails `HandlesResolveToTheirObject` by a shorter trace than `"root_overwrite"`'s; `MaxCrashes = 2` is not needed | Changed: the root probe is constrained, not the configuration scoped: `RootSeen` drops only while `swaps = 0`. The case it leaves out (a root probe after the swap without btime) has `limitations/ident_net_same_identity`'s evidence and is recorded there, so it gets no configuration of its own. A fixed root-plus-drop configuration, `MC_ident_net_root_btime_drop.cfg`, is expected to hold, with the review's `KnownRootBtimeKept` added; C9a and C9b use it, C9b's trace is written out, and `MaxCrashes = 2` is gone | 3.1; 3.2, "The root"; 3.3; 3.4; 5, C9a, C9b |
| HIGH §3.5 / §5 C8: ident lines carry no btime values or known flags, so the synthetic trace `ident_epoch_zero_mismatch` is rejected before and after S2 and never flips; the probe's key is `Trace.tla`'s; `T_IdRefresh` has no btime state to constrain | Changed, the brief's second option: the C8 evidence moves to recorder unit tests (T21, T22 and a new T28 on `IdentityResolved` and an epoch-0 row) and the synthetic C8 trace and the known-flags bullet are dropped; section 3.5 says why the gap is the recorder's C++ and that `Key` is read by `Trace.tla`. `T_IdRefresh` gets a btime state: every ident line's `st.bt` and a variable `rowBt`, with `KnownBtimeKept` in trace form, and its own synthetic spec test that claims no case. C8 now has no cell: question QC | 3.5; 4, T28; 5, C8; 6, S0b, S2; 7, QC |
| MED §3.2 root / R5: root-row writes by `WriteAttrs` (`RefreshAttrs` of nodeid 1 through `OpenRoot`, no `VerifyBackingIdentity`) are not modelled | Changed: a new action `RefreshRoot` writes `dbRootBt` under `"refresh_raw"` and `"refresh_overwrite"`; new cases C9d (dummy: `RootBtimeIsTheRoots`) and C9e (overwrite: `KnownRootBtimeKept`), red test T27 (GETATTR of `/` under the fault seam), fixed by S2; the P4 table names `OpenRoot` | 1.1, P4; 3.2, "The root"; 4, T27; 5, C9d, C9e |
| LOW/MED §3.2 Relink: must keep `fgen`; what it does to `rec[r]` decides whether C9c can fail | Changed: `Relink` keeps the nodeid's generation as `kin[r].gen` (`LinkRemoved` passes `row.fuse_gen`; a removed record exists only while the kernel holds the nodeid) and clears `rec[r]` (`removed_.erase`), so the next `Resolve` compares the reinstated row; both choices argued from the code | 3.2, `Relink` |
| LOW §3.2 root: `Init` of `rootBt` and `dbRootBt` unspecified; `dbRootBt` at 0 makes C7's base fail in the fixed spec | Changed: `rootBt` starts at a btime no file has, and `dbRootBt = dbRootOf = rootBt` (a populated database, as `dbSid = sid`) | 3.2, "The root" |
| LOW §3.5: the `AttrsFilled` reasoning is wrong (`FillAttrs` and `FillHeldAttrs` both emit it; an event in `WriteAttrs` cannot report "not written") | Changed: the line comes from each caller after its commit: `AttrsFilled` with `recorded` (`FillAttrs`, `FillHeldAttrs`, whose `SameAttrs` skip emits it with `false`), `OutOfBandChange` (`ReconcileAttrs`) and a new `AttrsWritten` (`RecordNewLink`); a skipped write has no line, since it changes no row; `WriteAttrs` runs inside the caller's transaction, so it could not wait for the commit | 2, B9; 3.5; 6, S2 |
| LOW (suspect) §3.4: "state counts unchanged" is likely false | Changed: the claim is gone; S0a records every existing configuration's state count before and after (`Relink`, `RefreshRoot`, `Refuse`'s rewrite, and `Refresh` under `BugSkipVerify` add states) and runs every existing known-bug cell again; the `Refresh` bullet no longer says it adds states only with `BtimeMayDrop` | 3.2, `Refresh`; 3.4 |
| LOW §3.3 `CompareAgrees`: the dummy stored at `RecordChild` comes from `"upsert_raw"`, so `CompareAgrees` cannot fail for it; its property is `KnownBtimeKept` | Changed: section 3.3 says what `CompareAgrees` catches and what it cannot; C1c's row splits the compare (`ident_record_child_raw`, `CompareAgrees`, T3) from the stored dummy (a new cell `ident_btime_unmasked_kept`, `"upsert_raw"`, `KnownBtimeKept`, T4) | 3.3; 5, C1c |
| Check (5), QA caveat: under option (a) R7's failing test lives in the commit message; T25 is a guard, T15 red only through C5b | Recorded in QA: the failure is quoted from the unchanged code in the red slice's commit, the fix slice quotes the flip, and Main is asked to confirm this meets R7; T25, T15 and T28's fallback are named as the tests that fit it less well | 7, QA |
| Check (5), suspect: v7 databases made between S4 and S2 may hold 0,0 rows that later read as a real epoch | Not changed: a question for Main, with the change option (a) would make | 7, QD |

**Consistency.** Every finding of both reviews is changed in the note or
carries its reason. Every case C1a-C10 has one row in section 5, and one
cell or more (C6b shares C6a's, C1c has two, C8's is the recorder's rule (R10),
and C10's is 25.40's) and at least one red test of section 4; every test
T1-T28 belongs to one case (two for T23 and T27) or is the guard T25;
and every fix slice of section 6 (S4, S2, S7) comes after S0a (and S0b,
for the refresh line) and has its red tests as its first commit (R8), as
the order table in section 6 shows.

### S0a: what the model changed

S0a (2026-11-04) put sections 3.1-3.4 into `formal/ident.tla` and ran every
configuration. Where it differs from the text above, or adds to it:

| Change | Why | Where |
|---|---|---|
| `Refresh(r)` also needs `rec[r] = None` | `Resolve(r)` answers a removed record's object before it reads the row, so a refresh there would write the row's btime from another object than the row's; the code reaches such a nodeid through the removed record's held descriptor, and writes no row | 3.2, `Refresh` |
| `Relink(r, n)` also needs `bState[rec[r]] = "alive"` | `Swap` makes the replaced backing's objects dead (out of reach); a LINK cannot bring one into the new backing | 3.2, `Relink` |
| The root row is not rolled back by `PowerLoss` | the model's `dur` holds the rows, not the root row, as it does not hold `dbSid`; recorded as an abstraction in `formal/README.md`. A start's root write is durable in the model (`Start` and `StartRefused` set `dur`), so only `RefreshRoot`'s could be lost; whether that matters is **(unverified)** and a question for Main | 3.2, "The root" |
| `rootBt` starts at `Max({GenOf[o] : o \in Objs}) + 1`, over `Objs` only | as written; in the root configurations `Objs = {o1, o2, o4}`, so `rootBt` is 3 there, and in `MC_ident_stubs.cfg` it is 6, which is also C5b's `ZeroBt`: harmless, since no root write reads `ZeroBt` there | 3.2, "The root" |
| State counts grew in every existing configuration | `Relink`, `RefreshRoot` and `Refuse`'s rewrite of an existing stub are new behaviour everywhere (section 3.4's last row). Distinct states before and after: `MC_ident.cfg` 11,351 to 14,361; `_oob` 49,833 to 69,511; `_power` 193,781 to 389,565; `_power_oob` 721,557 to 1,562,849; `_btime` 49,833 to 69,511; `_stubs` 217,366 to 1,362,097; `_target` 147,616 to 255,351; `_net` 53,574 to 63,030; `_target_net` 8,961 to 9,945. `formal/README.md` ("Configurations") gives the new counts and times | 3.4 |
| `ident_power_oob_test` is declared alone, class "largest", timeout "long"; `ident_stubs_test` gets timeout "long" | `MC_ident_power_oob.cfg` grew from 721,557 to 1,562,849 distinct states (9 min 47 s on two workers at load 7-12), past "moderate"'s 300 s; `MC_ident_stubs.cfg` from 217,366 to 1,362,097 (6 min 48 s). A later run took 4 min 37 s and 5 min 28 s | `formal/BUILD.bazel`, `formal/tlc_classes.bzl` |
| `MC_ident_stubs_btime_drop.cfg` and its three cells (C5a-C5c) have `MaxPowerLosses = 0` | with `MC_ident_stubs.cfg`'s one power loss, TLC passed 9.8 million distinct states in an hour and timed out; `StubBtimeIsItsBoundarys` compares a stub row's `bt` with the same row's `bobj`, which a power loss rolls back together, and no cell's counterexample takes one. Without it: 226,283 states, 1 min 14 s | 3.4 |
| The brief's `RowBtimeIsItsObjects` is not added | the note replaced it with `KnownBtimeKept` (the first review's third HIGH finding); S0a follows the note and asks Main | 3.3 |
