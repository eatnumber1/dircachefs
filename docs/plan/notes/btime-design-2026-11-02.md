# F332: design of the birth-time (btime) fix

Row F332 (F226), 2026-11-02. Status: draft, for Main before any code.
Written under
[design from the intent](/docs/rules/process/design-from-intent.md),
[formal model everything](/docs/rules/process/formal-model-everything.md)
and [the production path first](/docs/rules/process/design-note-path.md).
Code is cited by path and symbol
([cite by symbol](/docs/rules/style/cite-by-symbol.md)), in this checkout
(main at `f73df806`); the kernel is Linux v7.3-rc7, libfuse the pinned
3.18.2 (`MODULE.bazel`), the man pages man-pages 6.7. What was not
verified is marked **(unverified)**.

## 0. What F226 got right, and what it missed

F226 says `BindAttrs` in `dcfs/metadata_cache.cc` copies `stx_btime` into
the row without checking `STATX_BTIME` in `stx_mask`, and calls this
"unexposed today" because FUSE replies carry `struct stat`. The first half
holds. The second does not: **btime is already identity evidence**, at
three sites, so the unchecked copy can already lose a live object.

- `FindMatchingRows` (behind `cache::UpsertInode`) compares the stored
  btime with the probe's when `new_btime_known`: the mask bit is set and
  the value is nonzero.
- `VerifyBackingIdentity` in `dcfs/backing.cc` compares them when
  `btime_known`: the mask bit, a nonzero found value and a nonzero stored
  value. A mismatch forgets the row (`ForgetStale`) and replies ESTALE.
- `RecordChild` in `dcfs/backing.cc` compares `cached.btime` with the raw
  `child.stx.stx_btime`, with no mask check, to decide whether to call
  `ReconcileAttrs` before `cache::UpsertInode`.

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
   btime with the dummy. `cache::UpdateAttr` (behind `WriteAttrs`, after
   any attribute statx) does the same with no identity check at all.
2. The next probe or reopen gets the real btime with the bit set. Both
   values are known and nonzero, and they differ.
   `VerifyBackingIdentity` forgets the row and replies ESTALE;
   `UpsertInode` drops the row as stale and makes a new one.

Either way a live object loses its nodeid: the identity model's
`ServedWhileLive` (`formal/ident.tla`) is violated.

**Exposure.** In-kernel filesystems do not fill dummies (Linux v7.3-rc7
throughout). `fs/stat.c:181` (`vfs_getattr_nosec`) zeroes the `kstat`,
and `fs/stat.c:700` (`cp_statx`) copies `stat->btime` whatever the mask.
These set btime only together with the bit:
`fs/ext4/inode.c:6266` (`ext4_getattr`: only if the inode fits
`i_crtime`), `fs/xfs/xfs_iops.c:681` (`xfs_vn_getattr`: only v3 inodes),
`fs/btrfs/inode.c:8246` (`btrfs_getattr`: always) and `mm/shmem.c:1295`
(`shmem_getattr`). `fs/nfs/inode.c:958` (`nfs_getattr`) strips
`STATX_BTIME` from the request when the server lacks it and copies
`NFS_I(inode)->btime`, which is zero from inode init. A FUSE backing can
pass a dummy: `fs/fuse/dir.c:1432` (`fuse_do_statx`) copies `sx->btime`
whatever `sx->mask` says. So today's exposure is a FUSE backing, a
filesystem out of tree **(unverified: none surveyed)**, or a fault.

**A second divergence, from the model.** A reply without btime (bit clear,
field 0) overwrites a stored known btime with 0 and loses the F6
evidence. The model keeps it: `Upsert` in `formal/ident.tla` writes
`rows |-> [rs EXCEPT ![e].bt = IF i.bt # 0 THEN i.bt ELSE @]`. On the
backings above this needs one object's filesystem to stop reporting btime
(an NFS server that changes, say) **(unverified that NFS can do so for a
live inode)**.

**A third, not a bug in what is stored but in what is served.**
`MakeFuseOps` (`dcfs/fuse_ops.cc`) sets no `statx` op, so through dcfs a
statx never reports `STATX_BTIME` while the backing does. That diverges
from [behave like the backing](/docs/rules/design/behave-like-backing.md)
and is not recorded as a decision in `docs/design.md`. It is planned:
step 25.40 "Support FUSE_STATX" (`docs/plan/phases/25-style-convergence.md`),
and `docs/plan/notes/fuse-features-survey-2026-10-18.md` recommends
`ops.statx`.

## 1. Intent

dcfs behaves like the backing filesystem. For btime that means:

- **Now** (btime used, not served): dcfs's identity decisions rest only on
  btimes the backing reported. A btime the backing did not report is
  never stored as known, never compared and never overwrites one it did.
  An object keeps its nodeid while it lives, whatever the backing put in
  a field it disclaimed.
- **Once served** (25.40): a statx through dcfs reports `STATX_BTIME`
  exactly when the backing did for that object, with the same value. On a
  backing that does not support btime, dcfs does not either. Rename keeps
  an object's birth time; a replaced or copied object has its own.

### 1.1 The production path

Every btime dcfs handles goes this way, from the first input to the last
output. Steps P1-P7 are what the slices (section 5) name.

| Step | What happens | Where |
|---|---|---|
| P1 | The backing's statx, asking `kAttrMask` (`STATX_BASIC_STATS \| STATX_BTIME`) | `dcfs/backing.cc`: `ProbeObject`, `VerifyBackingIdentity`, the attribute stats behind `FillAttrs`, `RecordChild`'s listing; `backing::Statx` in `dcfs/backing_syscalls.h` |
| P2 | Deciding whether the btime is known (today: inline at each site, and not at all in `BindAttrs`, `WithStatx`, `ProbeOf`, `RecordChild`) | new: one helper, slice S1 |
| P3 | The identity compare | `FindMatchingRows`, `VerifyBackingIdentity`, `RecordChild` |
| P4 | The row write | `BindAttrs`, called by `UpdateMatchingRow`, `InsertNewRow`, `ReinstateInode`, `UpsertRoot`, `SetRefused` (the stub's attributes from the boundary root's statx), `UpdateAttr` (`WriteAttrs`); columns `kAttrColumns` in `dcfs/sql_statements.h`, `inodes.btime_s`/`btime_ns` and `stubs.btime_s`/`btime_ns` in `dcfs/schema.sql` |
| P5 | The row read | `DecodeAttr` into `CachedAttr::btime` (`dcfs/metadata_cache.h`), `GetStub`, `WithStatx`, `SameAttrs` |
| P6 | The protocol events and the trace | `ProbeOf` into `events::Probe`; `events::IdentityCheck` (`dcfs/protocol_events.h`); `Key` and `IdentityResolved` in `dcfs/testonly/trace_recorder.cc`; `formal/IdentTrace.tla` |
| P7 | The reply to the kernel | today `FuseRequest::ReplyAttr(const struct stat&, ...)` (no btime); with 25.40 a `fuse_reply_statx` from a new `statx` op |

At P7 the kernel side is fixed (Linux v7.3-rc7). LOOKUP, READDIRPLUS and
GETATTR carry `struct fuse_attr`, which has no btime.
`fs/fuse/dir.c:1539` (`fuse_update_get_attr`) sends FUSE_STATX only when
the caller asks for more than the basic stats and `!fc->no_statx`; an
ENOSYS reply sets `no_statx` for the connection and falls back to
GETATTR. `fs/fuse/inode.c:210` (`fuse_change_attributes_common`) records
`i_btime` and `FUSE_I_BTIME` only when the reply's mask has
`STATX_BTIME`. libfuse 3.18.2's `_do_statx` replies ENOSYS when
`op.statx` is null, which is today's dcfs.

## 2. Requirements

Each has an id; section 4 gives one failing test per id.

| Id | Requirement | Holds today? |
|---|---|---|
| B1 | A btime is known exactly when the reply sets `STATX_BTIME` (and, while 0 is the unknown sentinel, is nonzero: Q1). P2 decides it once; P3, P4 and P6 use only that decision. | no: `BindAttrs`, `WithStatx`, `ProbeOf` and `RecordChild` read the raw field |
| B2 | A poisoned reply (bit clear, field nonzero) is a reply without btime: nothing of its field is stored, compared, traced or served. | no: stored by `BindAttrs`, then compared (section 0) |
| B3 | Unsupported versus supported: on a backing that never reports btime, every row's btime is unknown and identity rests on the other evidence (as `MC_ident.cfg` configurations without `"btime"` in `Evidence`); on one that does, every row of a probed object holds it. | yes for supported in-kernel backings; no for a dummy-filling one (B2) |
| B4 | A reply without btime for an object whose row knows it keeps the known value (the model's `Upsert`), in every writer of P4 (Q2). | no: `BindAttrs` writes 0 over it |
| B5 | Rename keeps the object's row and btime. Replace leaves the name on the source's row, and the replaced row goes. A copy is a new object, so it gets a new row with the copy's btime. A hard link shares the row. Through dcfs (after 25.40), statx reports the same as the backing in each case. | rows: yes **(unverified: no test asserts btime across rename)**; served: no (P7) |
| B6 | Cache rows compatibility: a v6 row with `btime_s = 0`, `btime_ns = 0` (or NULL) reads as unknown; one with a nonzero btime reads as known. The schema change, if any (Q1), keeps both. | yes, by the 0 sentinel (`DecodeAttr`: NULL reads as 0) |
| B7 | FUSE replies: GETATTR, LOOKUP and READDIRPLUS carry no btime (the protocol has none). A FUSE_STATX reply (25.40) sets `STATX_BTIME` exactly when the row knows the btime, with its value, and never a dummy. | n/a until 25.40 |
| B8 | The identity use: the three compares of P3 agree with each other and with the model's `Agree` (unknown on either side agrees). | no: `RecordChild` compares raw values, so an unknown stored btime and a known reply count as different |
| B9 | The trace: a probe's key and its row's key (`Key` in the recorder) use the same known-or-unknown btime, and `IdentityCheck`'s `found_btime_known` is the P2 decision. | no: `ProbeOf` passes the raw field, so a poisoned probe's key differs from the row's once rows normalise |

B5's replace and copy and B3's two kinds of backing are facts of the
backing that dcfs inherits through P1 and P4. They are listed so the
served behaviour
(P7) is tested on them, not because today's code is suspected there.

## 3. The model

**Yes, a model cell.** btime is identity evidence, and identity is
modelled (`formal/ident.tla`, registry row `dcfs_identity` in
`tools/repo_shape_models.txt`, trace spec `formal/IdentTrace.tla`). The
model cannot see the bug today: `Btime(o)` is `GenOf[o]` when `"btime"`
is in `Evidence` and 0 otherwise, fixed per configuration, so a probe
never reports btime unknown with a dummy, and no action rewrites a
served row's `bt` (`Access` "changes nothing" for a served request).

**The change.**

- A constant `BtimeMayDrop` (a boolean). When it is TRUE, a probe of an
  object whose filesystem has `"btime"` may report it unknown. That is a
  nondeterministic choice in `IdentOf`'s callers (`Lookup`, `ProbeStat`,
  the start's probe), as a set of the possible identities rather than one.
  Existing configurations set it FALSE and keep their state counts.
- A constant `BugBtimeUnmasked`, with today's code as the bug. A dropped
  btime carries a dummy: a nonzero value, chosen as another object's
  `GenOf`, so that it can also collide. The fixed spec records 0 instead.
- The field: the row's `bt` already is "btime validity as a field of the
  attribute record", with 0 for unknown, so no new field is needed. If Q1
  chooses NULL in the cache, the model's 0 stays (it never needs epoch 0).
- An action `Refresh(r)` for a served request's attribute statx
  (`WriteAttrs`): it writes the row's `bt` under the Q2 rule. This is the
  path in section 0 that needs no `Upsert`. It is optional for the
  known-bug cell (`Upsert` alone shows it) but needed to model B4 in every
  P4 writer.

**Properties.** No new invariant is needed. `ServedWhileLive` catches the
lost nodeid (a live object's handle resolves to ESTALE or to a new row),
and `ReuseDetected` and `HeldResolvesToItsObject` keep holding with drops.
B4 could have a property of its own, `RowBtimeIsItsObjects`: a row's
`bt` is 0 or its object's `Btime`. It is cheaper to check and names the
cause, not the symptom (Q5).

**Configurations and cells.**

| Config or cell | What | Expected |
|---|---|---|
| `MC_ident_btime_drop.cfg` | `MC_ident_btime.cfg` with `BtimeMayDrop = TRUE` | every invariant holds |
| `ident_btime_unmasked` (known bug, `formal/BUILD.bazel` `KNOWN_BUGS`) | the drop config with `BugBtimeUnmasked` | `Invariant ServedWhileLive is violated` **(unverified until run)** |
| `ident_btime_zeroed` (known bug, if `Refresh` is added) | `Refresh` writes 0 over a known `bt` | `Invariant RowBtimeIsItsObjects is violated`; with only today's properties, a power-loss configuration's `HeldResolvesToItsObject` **(unverified)** |

**The trace spec.** Dropping btime is a value choice inside existing
actions, so `IdentTrace.tla` covers it once the recorder emits the P2
decision (B9). `Refresh` is a new action. Under formal-model-everything a
model change that adds actions gets its own trace spec, or the existing
one extended to follow them (Q5).

## 4. Tests that fail first

One per requirement. "Env" is the cheapest environment that exercises the
production path; every one runs in a QEMU guest
([tests in QEMU](/docs/rules/style/tests-in-qemu.md)).

| Test | Req | Production path | Env | Fails today because | Mutation it must kill |
|---|---|---|---|---|---|
| T1 `UpsertIgnoresAnUnreportedBirthTime` | B1, B2 | P2-P4 through `cache::UpsertInode` | `//dcfs:metadata_cache_test` | the poisoned upsert stores the dummy, so the following upsert with the real btime gets `created == true` | `BindAttrs` (or the helper) reading the raw field without the mask bit |
| T2 `UpdateAttrKeepsAKnownBirthTime` | B2, B4 | P4-P5 through `cache::UpdateAttr` then `cache::GetAttr` | `//dcfs:metadata_cache_test` | `GetAttr` returns the dummy (poisoned) or 0 (no btime) | the keep rule dropped from `kSqlUpdateAttr` |
| T3 `PoisonedStatxDoesNotStaleALiveObject` | B2, B8 | P1-P5: a fault statx in `FillAttrs`/`WriteAttrs`, then `OpenNode` → `VerifyBackingIdentity` with the real statx | `//dcfs:backing_fault_test` (has `--wrap=statx` and an ext4 disk; new `FaultState` field, e.g. `poison_btime`, reset in `TearDown`) | ESTALE: the stored dummy and the real btime differ | `VerifyBackingIdentity` or `UpdateAttr` using the raw field |
| T4 `UpsertKeepsAKnownBirthTimeOnOmission` | B4 | P3-P4 through `cache::UpsertInode` | `//dcfs:metadata_cache_test` | the second upsert writes 0 | `UpdateMatchingRow` binding the reply's unknown btime over the row's |
| T5 `RecordChildAgreesWithAnUnknownBirthTime` | B8 | P3 in `RecordChild` | `//dcfs:backing_test` **(unverified: what `ReconcileAttrs` changes that a test can see; if nothing, a unit test of the shared compare helper instead)** | an unknown stored btime and a known reply are "different" | `RecordChild` comparing raw values |
| T6 `ProbeKeyIgnoresAnUnreportedBirthTime` | B9 | P6: `ProbeOf` and `Key` | `//dcfs/testonly:trace_recorder_test` if `ProbeOf` is reachable from it; otherwise T3 with the recorder attached **(unverified: whether the fault test can attach a recorder)** | the probe's key carries the dummy | `ProbeOf` reading the raw field |
| T7 `V6RowWithZeroBirthTimeReadsUnknown` | B6 | P4-P5 across `UpgradeSchema` | `//dcfs:migrate_test` | passes today under the sentinel; it is red only if Q1 picks NULL (v7 must map 0 to NULL) | the migration dropped, or mapping 0 to a known epoch |
| T8 `StatxBirthTimeMatchesTheBacking` | B3, B5, B7 | P1-P7 through FUSE_STATX | a `//test/qemu` guest test with an ext4 disk (256-byte inodes), an ext4 made with `-I 128` (no btime), btrfs and xfs; after 25.40 | dcfs never reports `STATX_BTIME` | the statx op setting `STATX_BTIME` always, or serving a raw field |
| T9 `ident_btime_unmasked` | B2 (model) | the model of P2-P4 | `//formal:ident_btime_unmasked` (TLC) | n/a: it is the known-bug cell and must report its violation | the cell passing means the model cannot see the bug |

T8 cases: statx through `/mnt` equals statx of the same path in `/src`
(mask bit and value) for a new file, a renamed file, a file renamed over
another, a `cp` of it and a hard link to it, on each filesystem. Only the
ext4 `-I 128` filesystem covers B3's unsupported side
**(unverified that the guest's mke2fs accepts `-I 128` without
`-O ^metadata_csum`, or whether it needs more)**.

## 5. Slices

Each is its own small merge and names its step of section 1.1.

- **S0. Model** (P2-P4, as modelled): `BtimeMayDrop`, `BugBtimeUnmasked`,
  `MC_ident_btime_drop.cfg`, the cell `ident_btime_unmasked` (T9), and
  `Refresh` with its cell if Q5 says so. It comes first, under
  formal-model-everything; it changes no code.
- **S1. Decide once** (P2, P3): one helper, e.g.
  `std::optional<struct timespec> KnownBtime(const struct statx&)` beside
  `CachedAttr` in `dcfs/metadata_cache.h`, and one compare,
  `BtimesAgree`, the model's `Agree`. `FindMatchingRows`,
  `VerifyBackingIdentity` and `RecordChild` use them. Tests T5 (and T1's
  compare half).
- **S2. Store only what was reported** (P4, P5): `BindAttrs` binds the
  helper's result, and the row writers keep a known value on omission
  (`COALESCE`-style in `kSqlUpdateAttr` and `UpdateMatchingRow`'s update,
  per Q2). `WithStatx` uses the helper. Tests T1, T2, T3, T4. This slice
  fixes F226. Under the 0 sentinel (Q1) it needs no schema change.
- **S3. Trace** (P6): `ProbeOf` uses the helper; the recorder's keys
  follow. Test T6. It is separate so that a trace replay failing on S2
  points at the recorder, not the fix.
- **S4. Schema** (P4, P5), only if Q1 picks NULL: v7, mapping 0 to NULL in
  `inodes`; `kAttrMissing` and `CheckInodeRow` in
  `dcfs/testonly/invariant_checker.cc` stop treating a NULL btime as a
  missing attribute; `stubs` as Q6 says. Test T7.
- **S5. Serve** (P7): this is step 25.40, not part of F226. The `statx`
  op, `fuse_reply_statx` with `STATX_BTIME` from the row's known btime,
  and the GETATTR fallback. Test T8. It first verifies
  **(unverified)** that libfuse's `fuse_reply_statx` memcpy of
  `struct statx` into `fuse_statx_out.stat` matches the kernel's layout.

## 6. Open questions for Main or russ

**Q1. Unknown as NULL or as 0.** Today 0 means unknown everywhere (rows,
events, the model), so a genuine epoch-0 birth time (an image built with
`SOURCE_DATE_EPOCH=0` **(unverified that any filesystem keeps it as
btime)**) reads as unknown. Options: (a) keep the 0 sentinel and write 0
when the bit is clear: no migration, S4 dropped, and a served epoch-0
btime is reported unknown; (b) NULL columns: schema v7, the checker
change, and epoch 0 kept. F297 says the fix "needs a schema migration";
(a) shows it does not. Recommendation: (a) for F226. Revisit (b) with
25.40, the first time a value is served, and record (a)'s epoch-0 case
in `docs/design.md` as a divergence until then.

**Q2. Keep a known btime on omission, or overwrite.** The model keeps it
(`Upsert`); the code overwrites. Keeping it matches the model and keeps
F6 evidence across a reply that lacks it. Overwriting loses the evidence,
though it is "what the backing said last". A btime does not change for a
live object, so keeping it is never wrong for the same object, and P3
has already decided it is the same object before P4 writes. Recommendation:
keep, in every P4 writer, and say so in identity-match.

**Q3. Rows that already hold a dummy.** They cannot be told from real
ones. In-kernel backings zero the field (section 0), so such rows need a
FUSE or out-of-tree backing. Options: no repair; or drop every row's
btime at the upgrade (losing F6 evidence everywhere). Recommendation: no
repair. Phase 14 decision 3 says dcfs was never in production.

**Q4. Serving btime.** Today's statx through dcfs omits btime that the
backing has (section 0). Options: fold FUSE_STATX into F226; or keep it
as 25.40 after S2 and record today's divergence in `docs/design.md` now.
Recommendation: the latter; F226 is about what is stored, 25.40 about
what is served, and S5 depends on S1-S2 either way.

**Q5. Model scope.** Options: (a) only the probe drop and the
known-bug cell (S0 without `Refresh`), with the trace spec unchanged; (b)
also `Refresh`, `RowBtimeIsItsObjects`, and `IdentTrace.tla` extended to
follow the attribute writes. (a) shows the bug; (b) also models B4 in
`UpdateAttr`, which has no identity check. Recommendation: (b), since the
path in section 0 that loses an object most simply is `UpdateAttr`'s,
which (a) does not model.

**Q6. Stubs.** `stubs.btime_s`/`btime_ns` are NOT NULL and hold the
boundary root's btime, which no identity check reads
**(unverified beyond `GetStub` and `SetRefused`)**. Options: keep the
NOT NULL 0 sentinel, written through the helper; or rebuild the table
for NULL with Q1 (b). Recommendation: the sentinel, through the helper,
whatever Q1 decides.
