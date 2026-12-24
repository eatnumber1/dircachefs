\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------------- MODULE ident -------------------------------
(***************************************************************************)
(* The identity model: what a nodeid and its FUSE generation stand for,   *)
(* how dcfs mints and resolves them, and what an NFS client's handle      *)
(* reaches after the backing filesystem recycles an inode number, after a *)
(* crash, a power loss or a cache wipe, or after a change behind dcfs's   *)
(* back. README.md ("The identity model") explains it; this comment says   *)
(* what is in it.                                                          *)
(*                                                                         *)
(* The kernel puts (nodeid, generation) in an NFS file handle             *)
(* (fuse_encode_fh). Decoding one (fuse_get_dentry) uses the kernel's own  *)
(* inode for the nodeid if its generation matches, and otherwise sends    *)
(* LOOKUP(nodeid, ".") and returns ESTALE unless the reply's generation   *)
(* is the handle's (an ENOENT reply also becomes ESTALE). An entry reply  *)
(* whose generation differs from the one of the inode the kernel holds    *)
(* for that nodeid makes the kernel mark that inode bad (fuse_iget): its   *)
(* users get EIO, not ESTALE. Requests on an inode carry only the nodeid. *)
(*                                                                         *)
(* dcfs today (Target = FALSE; docs/design.md "Identity model"): a        *)
(* nodeid is a row id (AUTOINCREMENT), its generation a random number     *)
(* drawn when the row is made (UpsertInode); a row records the     *)
(* backing object's inode number, generation (FS_IOC_GETVERSION, 0 if it  *)
(* cannot be read), file handle and birth time, read by one probe through  *)
(* one O_PATH descriptor (ProbeObject). A request reaching the backing    *)
(* filesystem reopens the row's handle (open_by_handle_at) and compares   *)
(* the result with the row (VerifyBackingIdentity): ESTALE, and the row   *)
(* goes, if the handle is stale or reaches another object. A probe of a   *)
(* name invalidates the rows its object's inode number had for another    *)
(* object (UpsertInode). LOOKUP(nodeid, ".") is answered from the row.     *)
(* After an unclean shutdown, the start probes the rows of the dirty set  *)
(* by handle (ProbeRecoveredRows).                                         *)
(*                                                                         *)
(* Phase 14's target (Target = TRUE; the plan's phase 14): the nodeid     *)
(* is the backing inode number, the generation the backing generation     *)
(* from the handle; rows are keyed by inode number; LOOKUP(nodeid, ".")   *)
(* without a row opens the inode by number (any generation) and replies   *)
(* with the generation it finds, which the kernel compares.               *)
(*                                                                         *)
(* A network backing (step 14.10; docs/design.md "Backings without a      *)
(* filesystem UUID"): the backing may be replaced by another whose        *)
(* objects present byte-identical handles (Swap), which the start's root  *)
(* check refuses if the root's handle differs (StartRefused: the          *)
(* administrator deletes the database) and cannot see if it does not      *)
(* (SameIdentity: two filesystems exported under one fsid number, whose   *)
(* roots knfsd gives one handle: fs/nfsd/nfsfh.c:_fh_update, FILEID_ROOT, *)
(* v6.12 and v6.18): so the start also needs an object of the cache whose *)
(* change time is still its row's (Proven, CallsAnother, NoAnswer); the   *)
(* server may be out (ServerDown, ServerUp: requests reach                *)
(* nothing, EIO, and no row goes for it) and may come back with new       *)
(* handles (VolatileHandles); under Phase 14 an NFS client cannot open a  *)
(* nodeid without a row by its number (OpenByIno = FALSE).                *)
(*                                                                         *)
(* A btrfs subvolume below the backing (row F1346, the design russ        *)
(* approved on 2026-12-02, its generation as he chose on 2026-12-04) is   *)
(* served with an identity derived from it and stored nowhere: nodeid     *)
(* SubBase (2^63) plus its tree id, generation 32 bits of a hash of its   *)
(* uuid (GenOf, SubGen; dcfs makes 0 another value, and gives that value  *)
(* to an all-zero uuid, ZeroUuid, whose otransid is 0 too: row F1346 step *)
(* (b)(v)), and a tree id from PlaceBase - SubBase (2^62) up refused with *)
(* ENOTSUP. A snapshot's placeholder of a nested subvolume (Placeholders: *)
(* inode 2, no tree or uuid) has a nodeid from PlaceBase (2^63 + 2^62)    *)
(* up, from a counter in the database, and a random generation, both      *)
(* stored in its row (pRows). dcfs reads the backing through a private,   *)
(* non-recursive clone of its mount, made in a mount namespace whose      *)
(* mounts are private (russ, 2026-12-15, the clone-of-SOURCE plan's Q1),  *)
(* so no filesystem mounted below the backing appears (cview), and a      *)
(* directory another filesystem covers is served as itself; its requests  *)
(* run in the host's namespace, so a name the host has a mount on is      *)
(* EBUSY to them (Blocked). A handle of a subvolume is answered only if   *)
(* the subvolume is below SOURCE with no other subvolume between (Below). *)
(* SubvolBugs puts back the alternatives the design rejects. The kernel   *)
(* is cited at Linux v6.18, the release tag (read with git show           *)
(* v6.18:PATH), throughout.                                               *)
(*                                                                         *)
(* Invariants (the PROPERTIES section): no two references the kernel or   *)
(* an NFS client holds with one (nodeid, generation) stand for different  *)
(* objects (OneHandleOneObject); a nodeid the kernel holds, and a handle  *)
(* the kernel accepts, resolve to their object or to ESTALE               *)
(* (HeldResolvesToItsObject, HandlesResolveToTheirObject); a handle of an *)
(* object that still exists is served (ServedWhileLive), one of an object *)
(* that is gone is not (GoneIsStale); a row whose object is gone resolves *)
(* to ESTALE at every entry point, and no probe of another object takes   *)
(* it over (ReuseDetected); dcfs never makes the kernel mark an inode bad *)
(* (NoBadInode); a subvolume's handle survives a wipe and a power loss     *)
(* (SubvolServedWhileLive); dcfs never serves a mount below the backing   *)
(* (NoMountServed); no nodeid stands for both a file and a subvolume      *)
(* (NodeidKindsDisjoint); SOURCE's own mount stays busy while dcfs runs    *)
(* (SourceBusyWhileServing); no handle decodes to a subvolume outside     *)
(* SOURCE or inside a stub (OnlySourceDecoded); dcfs never removes or     *)
(* moves a name the host has a mount on (HostMountsKept); no two nodeids   *)
(* the kernel holds stand for one live object (OneObjectOneNodeid).        *)
(*                                                                         *)
(* Abstractions:                                                           *)
(*  - One directory, names Names; objects Objs. Each file has a fixed     *)
(*    inode number (InoOf: two files of one backing with one number are a *)
(*    recycling) and a generation and birth time no other file on its     *)
(*    backing has (GenOf); a subvolume's identity is below. What dcfs can *)
(*    see of an object is Evidence: the generation in the handle (ext4,   *)
(*    xfs, btrfs), FS_IOC_GETVERSION (regular files and directories on    *)
(*    those), the birth time. 0 is "unknown"; ZeroBt is the code's known  *)
(*    0 (the epoch). A probe may report a birth time omitted or poisoned  *)
(*    (BtimeMayDrop: STATX_BTIME clear, with or without a dummy).         *)
(*  - A row does not say which filesystem its object is on, here and in   *)
(*    the code: one database serves one, SOURCE's. The database records   *)
(*    which (dbSid), and only the start's comparison of it (RootChecked)  *)
(*    keeps one filesystem's rows from standing for another's objects     *)
(*    (known_bugs/ident_net_no_source_check). While dcfs runs, the clone  *)
(*    pins the filesystem, no mount shows in it (NoMountServed), and a    *)
(*    subvolume below it has no row in `rows'.                            *)
(*  - Random generations are fresh: a draw never repeats an earlier one   *)
(*    (the design's 2^-32 per reissued nodeid is taken as zero).          *)
(*  - Each request is one step. A probe is one step too: the code reads   *)
(*    everything through one O_PATH descriptor, which pins the inode, so  *)
(*    no recycling can come between its reads. ProbeByName puts back the  *)
(*    alternative (each read resolves the name again; three steps, in     *)
(*    ProbeOrder) to show that the descriptor, not the order, is what     *)
(*    makes the probe sound (the 26.3 question).                          *)
(*  - A cached dentry answers as the probe would (dcfs.tla's              *)
(*    CacheNeverWrong); lookup counts, open files and the held            *)
(*    descriptor are lifetime.tla's: here a removed record answers for an *)
(*    object unlinked through dcfs until the kernel evicts the nodeid.    *)
(*  - A power loss rolls the database back to its last durable commit (a  *)
(*    phase 1, a durable point or checkpoint, the start: Persist); the    *)
(*    filesystem keeps what it did but subvolume creates btrfs had not    *)
(*    committed (fsNew), which it may take back (dcfs.tla's crash states  *)
(*    cover the rest). A cache wipe happens while dcfs is stopped.        *)
(*  - The root (nodeid 1, generation 0) is modelled only by its birth    *)
(*    time (rootBt), which the start compares with the root row's.         *)
(*  - A subvolume is one object with a tree id and a generation; only its *)
(*    identity is modelled. Its tree id is not handed out again while     *)
(*    dcfs's clone keeps the btrfs superblock open (treeSeen; Unassume    *)
(*    takes that back). Its generation is GenOf (for an all-zero uuid,    *)
(*    ZeroUuid, the fixed value ZeroHash), and RedrawGen once a          *)
(*    start draws again the uuid of a root item an older kernel wrote     *)
(*    (OldRootItems, redrawn). README.md, "The identity model", gives the *)
(*    kernel's side, the rulings and the assumptions.                     *)
(*  - A mount is the root of another filesystem, at a name: mnt is the   *)
(*    host's, cview what dcfs's clone shows (nothing, in the design).     *)
(*  - A subvolume elsewhere (SubParent: beside SOURCE, nested one level   *)
(*    in another, or the one SOURCE is in: SOURCE's own root, or a root   *)
(*    above SOURCE) is static and reached only by a handle a client builds *)
(*    (Forged). Nested subvolumes below the directory and dcfs's RMDIR of *)
(*    a subvolume (EBUSY, the plan's B8) are not modelled; a placeholder  *)
(*    (the plan's B9) only for its identity: its handle never decodes on  *)
(*    btrfs, so dcfs's LOOKUP(nodeid, ".") answers from its row.          *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS
    Objs,          \* backing objects (files and directories, and Subvols)
    Names,         \* the names of the directory
    InitBName,     \* the object at each name at the start (or None)
    InoOf,         \* each object's inode number
    GenOf,         \* each object's generation (and birth time): no other
                   \* file on the same backing has it; a subvolume's is
                   \* its derived one
    Subvols,       \* objects that are btrfs subvolumes (row F1346)
    TreeOf,        \* each subvolume's tree id
    SubParent,     \* where each subvolume is: "src" (in the directory, on
                   \* SOURCE's filesystem), "out" (beside SOURCE: outside
                   \* it), "self" (SOURCE is its root, served as the root
                   \* directory), "above" (SOURCE is a directory inside
                   \* it), or the subvolume it is nested in
    ZeroUuid,      \* subvolumes whose root item holds an all-zero uuid
                   \* (and otransid 0): their generation is ZeroHash
    OldRootItems,  \* subvolumes whose root item an older kernel wrote: a
                   \* uuid drawn at each open of the superblock
    SubBase,       \* 2^63: a subvolume's nodeid is SubBase + its tree id
    Placeholders,  \* objects that are snapshot placeholders of nested
                   \* subvolumes (inode 2 on btrfs): no tree, no uuid
    PlaceBase,     \* 2^63 + 2^62: placeholders' nodeids count up from here
    MaxPlaceIds,   \* bound on placeholder nodeids handed out
    MountRoots,    \* roots of other filesystems the host may mount at a name
    InitMnt,       \* the host's mount at each name at the start (or None)
    Evidence,     \* what identifies an object besides its inode number:
                   \* a subset of {"handle_gen", "getversion", "btime"}
    MaxRowId,      \* rows' nodeids are 1..MaxRowId (today)
    MaxMints,      \* bound on random generations drawn
    MaxHandles,    \* bound on the NFS client's handles
    MaxCrashes,    \* bound on daemon crashes
    MaxPowerLosses, \* bound on power losses
    MaxWipes,      \* bound on cache wipes
    Target,        \* Phase 14's identity instead of today's
    OutOfBand,     \* the backing directory changes behind dcfs's back
    ProbeByName,   \* a probe's reads each resolve the name (not the code)
    ProbeOrder,    \* ... "handle_first" (the code's order) or "gen_first"
    \* Network backings (step 14.10; docs/design.md "Backings without a
    \* filesystem UUID"):
    SwapBName,     \* the directory of another backing that may replace
                   \* this one (Swap), or None at every name
    SameIdentity,  \* ... which presents the same identity: f_type and the
                   \* root's handle (one fsid number on two filesystems)
    MaxSwaps,      \* bound on swaps
    SwapWhileUp,   \* a swap may come while dcfs runs, not only between runs
    MaxOutages,    \* bound on server outages (ServerDown, then ServerUp)
    VolatileHandles, \* the server hands out new handles after an outage
    TransientEstale, \* during an outage the backing answers ESTALE (an
                   \* export not loaded yet), not EIO or a wait
    OpenByIno,     \* Phase 14: a nodeid without a row can be opened by its
                   \* number (ext4, xfs, btrfs; not an NFS client)
    \* Bugs, each put back by one constant (known_bugs/ident_*):
    BugSkipVerify,     \* no identity statx after open_by_handle_at
    BugGenFromId,      \* a row's generation follows from its id (a counter)
    SubvolBugs,        \* row F1346's rejected alternatives, by name:
                       \* "shared_nodeid" (one nodeid for every subvolume),
                       \* "no_tree_limit" (no ENOTSUP: the sum wraps),
                       \* "recursive_clone" (AT_RECURSIVE),
                       \* "shared_propagation" (no mount_setattr),
                       \* "otransid_generation" (the otransid's low 32
                       \* bits as every subvolume's generation, the design
                       \* of 2026-12-02 before russ's ruling of 2026-12-04),
                       \* "no_source_hold" (a start takes no descriptor
                       \* on SOURCE's own mount, only its clone),
                       \* "clone_then_private" (open_tree in the host's
                       \* namespace, then mount_setattr: the window of
                       \* Linux 6.15),
                       \* "requests_in_private_ns" (dcfs serves from the
                       \* private namespace it made its clone in),
                       \* "no_below_check" (a handle's subvolume served
                       \* wherever it is), "walk_crosses_subvols" (the
                       \* decode's walk up from it crosses subvolumes),
                       \* "no_own_check" (the decode does not refuse a root
                       \* on SOURCE's own st_dev),
                       \* "placeholder_fixed_gen" (generation 1 for every
                       \* placeholder, not a random one),
                       \* "tree_limit_at_subbase" (tree ids refused only
                       \* from SubBase, 2^63, not PlaceBase - SubBase)
                       \* and, not a subvolume's, row F1632's
                       \* "relink_unrecorded_new_row" (a resolve that
                       \* finds an object a removed record holds makes it
                       \* a new row and nodeid, as before the row) and
                       \* "relink_unrecorded_evict_drops" (the last FORGET
                       \* of a record whose object has a name again drops
                       \* it with no row, as before the row), or row
                       \* F1628's "nameless_estale_believed" (an ESTALE is
                       \* believed for an object with no cached name),
                       \* and the start's proof on a network backing:
                       \* "root_alone_proves" (the root's handle is enough),
                       \* "handle_alone_proves" (a row's handle that opens
                       \* is, its change time not compared: btrfs's
                       \* generations are transaction numbers),
                       \* "unproven_kept" (a cache with nothing to try is
                       \* served) and "estale_is_another" (ESTALE counts
                       \* as an object that is not the row's)
    Unassume,          \* assumptions taken back, by name:
                       \* "tree_reuse_while_up" (treeSeen),
                       \* "zero_uuid_later" (ZeroFirstOnTree),
                       \* "copied_change_time" (another backing's object
                       \* with a row's handle may have its change time too:
                       \* a copy of the filesystem, a replica),
                       \* "relink_record_fails" (a LINK's record may fail
                       \* after its linkat: RelinkUnrecorded; no other
                       \* record of the model fails),
                       \* "recovered_nameless_unreadable" (at the start after
                       \* a crash the backing answers ESTALE for a live
                       \* object whose cached name the recovery dropped)
    BugRowIdFromMax,   \* a row's id is MAX(id) + 1, not AUTOINCREMENT
    BugNoSourceCheck,  \* the start does not compare the backing's identity
    BugForgetOnError,  \* a row goes on any error from the backing, not only
                       \* on an ESTALE the parent check confirms
    BugUnconfirmedEstale, \* a row goes on an ESTALE the parent check could
                       \* not confirm (the code before row F1628's
                       \* step 3, at depth two)
    \* The birth time (row F332; docs/plan/notes/btime-design-2026-11-02.md):
    BtimeMayDrop,  \* a probe of an object with a birth time may report it
                   \* omitted or poisoned (STATX_BTIME clear, with a dummy)
    ZeroBt,        \* the model's value for the code's known btime 0 (the
                   \* epoch); 0 is unknown
    SwapRootBt,    \* "same" or "other": the swapped backing's root's btime
    BtimeBugs      \* today's btime behaviours put back, by name (the
                   \* note's section 3.1; known_bugs/ident_*)

None == "none"
Estale == "estale"
\* A request reaching the backing during a server outage fails (soft mount)
\* or waits until it ends (hard mount); either way it reaches no object.
Eio == "eio"

Files == Objs \ (Subvols \cup Placeholders)
\* The objects only the other backing has (Swap brings them).
SwapObjs == {SwapBName[n] : n \in Names} \ {None}
RowIds == 1..MaxRowId
Inos == {InoOf[o] : o \in Files}
\* The nodeids of files and directories: row ids, or (Phase 14) inode numbers.
Ids == IF Target THEN Inos ELSE RowIds

\* A subvolume dcfs serves (a tree id from PlaceBase - SubBase, 2^62, up is
\* refused with ENOTSUP: dcfs/subvolume.cc, DeriveSubvolumeIdentity), and
\* its nodeid: SubBase + tree id, which no_tree_limit lets wrap past 2^64,
\* and shared_nodeid makes SubBase for every one; tree_limit_at_subbase
\* refuses only from SubBase up, which leaves the placeholders' nodeids open.
Servable(s) ==
    \/ "no_tree_limit" \in SubvolBugs
    \/ /\ "tree_limit_at_subbase" \in SubvolBugs
       /\ TreeOf[s] < SubBase
    \/ TreeOf[s] < PlaceBase - SubBase
SubId(s) ==
    IF "shared_nodeid" \in SubvolBugs THEN SubBase
    ELSE (SubBase + TreeOf[s]) % (2 * SubBase)
SubIds == {SubId(s) : s \in {x \in Subvols : Servable(x)}}
\* The placeholders' nodeids, PlaceBase up (cache_state.last_placeholder_id).
PlaceIds == {PlaceBase + k : k \in 0..(MaxPlaceIds - 1)}
AllIds == Ids \cup SubIds \cup PlaceIds
\* Placeholders' nodeids are above every subvolume's and below 2^64.
ASSUME /\ SubBase < PlaceBase /\ PlaceBase + MaxPlaceIds <= 2 * SubBase
       /\ Placeholders \subseteq Objs /\ Placeholders \cap Subvols = {}

\* Row ids and Phase 14's inode numbers are below 2^63 (an int64 row id; an
\* inode number of ext4 or xfs), so only a subvolume's nodeid is above.
\* btrfs's are not bounded so: its objectids run from 256 up to 2^64 - 256
\* (BTRFS_FIRST_FREE_OBJECTID, BTRFS_LAST_FREE_OBJECTID,
\* include/uapi/linux/btrfs_tree.h, Linux v6.18), and only dcfs's refusal
\* of an inode number at or above 2^63 (RefuseReservedIno in
\* dcfs/backing.cc) keeps them below. No configuration combines Target with
\* Subvols; one that does must model that refusal, and show that a
\* refused file is never replied, before this holds for it.
ASSUME \A r \in Ids : r < SubBase
\* dcfs's derived generation is never 0 (the design's rule; the model
\* also uses 0 for "no answer").
ASSUME \A s \in Subvols : GenOf[s] # 0
\* A root item the kernel's reset read (OldRootItems) has a random uuid,
\* never an all-zero one; the kernel writes a uuid into every root item it
\* makes, so only the subvolumes at the start can be old.
ASSUME /\ ZeroUuid \subseteq Subvols /\ OldRootItems \subseteq Subvols
       /\ ZeroUuid \cap OldRootItems = {}
       /\ \A s \in OldRootItems : \E n \in Names : InitBName[n] = s
\* Where a subvolume is (SubParent; the plan's slice S3, gap (ii)): one
\* that is ever at a name of the directory is "src"; one elsewhere,
\* beside SOURCE ("out") or nested one level deep in another (one named
\* at the start, or one outside), is live from the start, is at no name
\* of the directory, and is neither made nor deleted: only the decode of
\* a handle reaches it (DotLookup, Forged).
ASSUME /\ SubParent \in [Subvols -> {"src", "out", "self", "above"} \cup
                                    Subvols]
       /\ \A s \in Subvols :
            SubParent[s] \in Subvols =>
              /\ SubParent[SubParent[s]] \in {"src", "out"}
              /\ SubParent[SubParent[s]] = "src" =>
                   \E n \in Names : InitBName[n] = SubParent[s]
       /\ \A n \in Names : InitBName[n] \in Subvols =>
                             SubParent[InitBName[n]] = "src"
       /\ ZeroUuid \cup OldRootItems \subseteq {s \in Subvols :
                                                  SubParent[s] = "src"}

\* A subvolume that is not in the directory: outside SOURCE, or inside a
\* subvolume below it, which dcfs shows as a stub and refuses inside.
Elsewhere(o) == o \in Subvols /\ SubParent[o] # "src"

Max(S) == CHOOSE x \in S : \A y \in S : y <= x

\* A subvolume's derived generation (row F1346; russ, 2026-12-04): 32 bits
\* of a hash of its uuid, GenOf; for an all-zero uuid (ZeroUuid) the one
\* fixed value, ZeroHash: the hash of the zeros, and the low 32 bits of its
\* otransid, never 0, which russ's ruling (row F1346, question (1)) gives
\* it, since every such root item has otransid 0 (step (b)(v): no
\* btrfs-progs sets one, and the kernel sets one only on a root it makes);
\* once its uuid is drawn again (redrawn, after the
\* variables) the hash of the new one, above every GenOf (RedrawGen): no
\* subvolume of its tree id had it before (two redrawn ones with one GenOf
\* share it).
MaxGen == Max({GenOf[o] : o \in Objs})
RedrawGen(s) == MaxGen + GenOf[s]
ZeroHash == 2 * MaxGen + 1

-----------------------------------------------------------------------------
(* What dcfs can see of an object (ProbeObject): its inode number *)
(* (statx), its file handle (name_to_handle_at: inode number and, where    *)
(* the filesystem encodes one, generation), its generation                 *)
(* (FS_IOC_GETVERSION) and its birth time (statx). 0 is "unknown"; a      *)
(* probe may also lose the birth time (Seen, after the variables).         *)

HGen(o) == IF "handle_gen" \in Evidence THEN GenOf[o] ELSE 0
VGen(o) == IF "getversion" \in Evidence THEN GenOf[o] ELSE 0
Btime(o) == IF "btime" \in Evidence THEN GenOf[o] ELSE 0
\* IdentOf(o), after the variables: also the handle's epoch (hep), which
\* changes the bytes of every handle when a server with volatile handles
\* comes back (ServerUp).

\* A birth time the code takes as known (KnownBtime): reported, which the
\* model's 0 says it was not; under "zero_unknown" (today's nonzero tests)
\* the epoch is not either.
KnownBt(v) == v # 0 /\ ~("zero_unknown" \in BtimeBugs /\ v = ZeroBt)

\* Two birth times agree unless both are known and differ (BtimesAgree).
BtAgree(x, y) == ~KnownBt(x) \/ ~KnownBt(y) \/ x = y

\* The birth time a writer stores from a probe result i over the stored one
\* (old): the reported one; a writer that reads the raw field (raw) stores
\* a poisoned reply's dummy; an unknown one keeps the stored one unless the
\* writer overwrites (over), and is stored as the epoch under
\* "unknown_as_zero" (the NOT NULL columns).
Written(old, i, raw, over) ==
    LET v == IF raw THEN i.raw ELSE i.bt IN
    IF ~over /\ ~KnownBt(v) THEN old
    ELSE IF ~KnownBt(v) /\ "unknown_as_zero" \in BtimeBugs THEN ZeroBt
    ELSE v

\* The recorder's own test of a known birth time (IdentityResolved, Key):
\* under "trace_zero_unknown" (today's nonzero test) the epoch is unknown.
TracedKnown(v) ==
    KnownBt(v) /\ ~("trace_zero_unknown" \in BtimeBugs /\ v = ZeroBt)

\* The "bt" outcome of a resolve line, from the two sides' known flags and
\* values.
BtOutcome(kx, ky, x, y) ==
    IF ~kx \/ ~ky THEN "unknown" ELSE IF x = y THEN "same" ELSE "other"

\* A row (inodes): `obj` is the object it was made for (checking only). A
\* subvolume has none.
NoRow == [ex |-> FALSE, obj |-> None, ino |-> 0, hino |-> 0, hgen |-> 0,
          hep |-> 0, gen |-> 0, bt |-> 0, fgen |-> 0]
FileRow(x, i, g) ==
    [ex |-> TRUE, obj |-> x, ino |-> i.ino, hino |-> i.hino,
     hgen |-> i.hgen, hep |-> i.hep, gen |-> i.gen,
     bt |-> Written(0, i, "upsert_raw" \in BtimeBugs, TRUE), fgen |-> g]

\* A kernel inode: the generation it was made with, and the object of the
\* reply that made it (checking only).
NoK == [held |-> FALSE, gen |-> 0, obj |-> None]

\* A placeholder's row (subvolumes): the object at its name (checking only)
\* and its generation.
NoPRow == [ex |-> FALSE, obj |-> None, gen |-> 0]
NoPRows == [p \in PlaceIds |-> NoPRow]

\* Two values of one field agree unless both are known and differ.
Agree(x, y) == x = 0 \/ y = 0 \/ x = y

\* VerifyBackingIdentity: the object a reopened handle reached is the row's
\* (inode number; generation and birth time where both are known).
SameObject(row, i) ==
    row.ino = i.ino /\ Agree(row.gen, i.gen) /\ BtAgree(row.bt, i.bt)

\* FindMatchingRows (UpsertInode): a row with this inode number is this
\* object's if the generations agree, the handle bytes are equal and the
\* birth times agree.
UpsertMatch(row, i) ==
    /\ row.ino = i.ino /\ Agree(row.gen, i.gen)
    /\ row.hino = i.hino /\ row.hgen = i.hgen /\ row.hep = i.hep
    /\ BtAgree(row.bt, i.bt)

-----------------------------------------------------------------------------

VARIABLES
    bName,     \* the backing directory: the object at each name, or None
    bState,    \* each object: "unborn", "alive" or "dead" (freed)
    rows,      \* rows[r]: nodeid r's row, or NoRow
    nextId,    \* the next row id (AUTOINCREMENT)
    dirty,     \* the dirty set: rows mutated since the last sync point
    dur,       \* the last durable commit: [rows, nextId, dirty]
    rec,       \* rec[r]: the object a removed record answers for, or None
    kin,       \* kin[r]: the kernel's inode for nodeid r (this mount), or NoK
    nfs,       \* the NFS client's handles: [id, gen, obj]
    mints,     \* random generations drawn so far
    probe,     \* a probe by name in flight (ProbeByName), or NoProbe
    run,       \* "up", or "down" (stopped, crashed), or "cloning" (a
               \* start between its open_tree and its mount_setattr: only
               \* with "clone_then_private")
    clean,     \* the last run shut down cleanly (the clean-shutdown flag)
    crashes, powers, wipes,  \* counts, for the bounds
    badMade,   \* dcfs made the kernel mark an inode bad (history)
    \* Network backings:
    sid,       \* the identity the backing presents (1, or 2 after a swap
               \* to a backing with another one)
    dbSid,     \* the identity the database recorded when it was created
    srv,       \* the server: "up", or "down" (an outage)
    hep,       \* the epoch of the server's handles (VolatileHandles)
    swaps, outages,  \* counts, for the bounds
    \* The birth time:
    rootBt,    \* the backing root's birth time (0 without "btime")
    dbRootBt,  \* the root row's
    dbRootOf,  \* the rootBt dbRootBt was last written from (checking only)
    dbAt,      \* the backing (fs) and the mount of it (mnt) of the last
               \* start: whose root's change time the root row has, and
               \* cache_state's boot_id and mount_id
    cmpSplit,  \* a listing's compare differed from BtAgree (history)
    \* Subvolumes and mounts (row F1346):
    mnt,       \* the host's mount at each name, or None
    cview,     \* the mount dcfs's clone shows at each name, or None
    treeSeen,  \* the tree ids live at the start or handed out since: btrfs
               \* hands none of them out while its superblock stays open
    redrawn,   \* the OldRootItems whose uuid an open of the superblock drew
               \* again since the start
    mntServed, \* dcfs served a mount below the backing (history)
    srcMounted, \* SOURCE's own mount, in the caller's mount namespace, is
               \* there
    srcHeld,   \* dcfs holds a descriptor on it (russ, 2026-12-10)
    nsMnt,     \* the mounts on each name in the mount namespace dcfs's
               \* requests run in, where the host's own differ (only with
               \* "requests_in_private_ns": the copy its start made)
    hostMntMoved, \* a request of dcfs's removed or moved a name the host
               \* has a mount on (history)
    \* A power loss of the backing (row F1416):
    fsNew,     \* the subvolumes made behind dcfs's back since the last
               \* power loss: btrfs may not have committed their create
    rolled,    \* the subvolumes a power loss took back (history)
    \* Snapshot placeholders (the plan's B9):
    pRows,     \* pRows[p]: placeholder nodeid p's row, or NoPRow
    nextPlace  \* the next placeholder nodeid's offset from PlaceBase
               \* (cache_state.last_placeholder_id + 1)

countVars == <<crashes, powers, wipes>>
netVars == <<sid, dbSid, srv, hep, swaps, outages>>
rootVars == <<rootBt, dbRootBt, dbRootOf, dbAt>>
mntVars == <<mnt, cview, treeSeen, mntServed, redrawn, srcMounted>>
fsVars == <<fsNew, rolled>>
nsVars == <<nsMnt, hostMntMoved>>
placeVars == <<pRows, nextPlace>>
vars == <<bName, bState, rows, nextId, dirty, dur, rec, kin, nfs, mints,
          probe, run, clean, countVars, badMade, netVars, rootVars, cmpSplit,
          mntVars, fsVars, srcHeld, nsVars, placeVars>>

\* What a probe of o that reports everything sees: `bt` is the birth time
\* the code decides it knows, `raw` the statx field (a dummy when
\* poisoned).
IdentOf(o) == [ino |-> InoOf[o], hino |-> InoOf[o], hgen |-> HGen(o),
               hep |-> hep, gen |-> VGen(o), bt |-> Btime(o), raw |-> Btime(o)]

\* What a probe of o may see: reported; with BtimeMayDrop, also omitted
\* (bt and raw 0) or poisoned (bt 0, raw another object's birth time).
Seen(o) ==
    {IdentOf(o)}
    \cup IF BtimeMayDrop /\ Btime(o) # 0
         THEN {[IdentOf(o) EXCEPT !.bt = 0, !.raw = d] :
                 d \in {0} \cup ({GenOf[x] : x \in Objs} \ {Btime(o)})}
         ELSE {}

\* What the start's probe of the backing root may see (ProbeRoot): only
\* before a swap may it drop (the note's section 3.2, "The root").
RootSeen ==
    {[bt |-> rootBt, raw |-> rootBt]}
    \cup IF BtimeMayDrop /\ rootBt # 0 /\ swaps = 0
         THEN {[bt |-> 0, raw |-> d] :
                 d \in ({0} \cup {GenOf[o] : o \in Objs} \cup {rootBt + 1})
                        \ {rootBt}}
         ELSE {}

NoProbe == [n |-> None, st |-> None, ino |-> 0, bt |-> 0, raw |-> 0,
            hino |-> 0, hgen |-> 0, hep |-> 0, gen |-> 0, step |-> 0]

Durable == [rows |-> rows, nextId |-> nextId, dirty |-> dirty,
            pRows |-> pRows, nextPlace |-> nextPlace]
\* The durable copy of a new database.
FreshDurable == [rows |-> [r \in Ids |-> NoRow], nextId |-> 1, dirty |-> {},
                 pRows |-> NoPRows, nextPlace |-> 0]

RowType == [ex : BOOLEAN, obj : Files \cup {None}, ino : Nat, hino : Nat,
            hgen : Nat, hep : Nat, gen : Nat, bt : Nat, fgen : Nat]

NoMounts == [n \in Names |-> None]
\* The mounts of the private namespace a start makes, where dcfs's requests
\* run only with "requests_in_private_ns": a copy of the host's (unshare
\* with CLONE_NEWNS copies the caller's mount tree, fs/namespace.c:
\* copy_mnt_ns, Linux v6.18); otherwise none are kept (Blocked reads the
\* host's own).
NsCopy(m) ==
    IF "requests_in_private_ns" \in SubvolBugs THEN m ELSE NoMounts
\* The clone dcfs reads the backing through, made at its start: none of
\* the host's mounts below (OPEN_TREE_CLONE without AT_RECURSIVE), or with
\* recursive_clone all of them.
Clone(m) == IF "recursive_clone" \in SubvolBugs THEN m ELSE NoMounts
\* The tree ids of the live subvolumes: what btrfs knows at the open of
\* its superblock (fs/btrfs/disk-io.c:btrfs_init_root_free_objectid, Linux
\* v6.18, starts past the highest).
LiveTrees == {TreeOf[s] : s \in {x \in Subvols : bState[x] = "alive"}}
\* The subvolumes a power loss took back on s's tree id. With the otransid
\* as the generation (otransid_generation), the transaction counter rolls
\* back with the create, so s, made on that tree id after the power loss,
\* can get the otransid one of them had: the model takes that worst case.
RolledOnTree(s) == {t \in rolled : TreeOf[t] = TreeOf[s] /\ t # s}
\* A subvolume's generation, as dcfs derives it now.
SubGen(s) ==
    IF s \in redrawn THEN RedrawGen(s)
    ELSE IF s \in ZeroUuid THEN ZeroHash
    ELSE IF "otransid_generation" \in SubvolBugs /\ RolledOnTree(s) # {}
    THEN GenOf[CHOOSE t \in RolledOnTree(s) : TRUE]
    ELSE GenOf[s]

TypeOK ==
    /\ bName \in [Names -> Objs \cup {None}]
    /\ bState \in [Objs -> {"unborn", "alive", "dead"}]
    /\ rows \in [Ids -> RowType]
    /\ nextId \in Nat
    /\ dirty \subseteq Ids
    /\ rec \in [Ids -> Files \cup {None}]
    /\ kin \in [AllIds -> [held : BOOLEAN, gen : Nat, obj : Objs \cup {None}]]
    /\ nfs \subseteq [id : AllIds, gen : Nat, obj : Objs]
    /\ mints \in 0..MaxMints
    /\ run \in {"up", "down", "cloning"} /\ clean \in BOOLEAN
    /\ badMade \in BOOLEAN
    /\ sid \in {1, 2} /\ dbSid \in {0, 1, 2}
    /\ srv \in {"up", "down"} /\ hep \in Nat
    /\ swaps \in 0..MaxSwaps /\ outages \in 0..MaxOutages
    /\ rootBt \in Nat /\ dbRootBt \in Nat /\ dbRootOf \in Nat
    /\ dbAt \in [fs : Nat, mnt : Nat]
    /\ cmpSplit \in BOOLEAN
    /\ mnt \in [Names -> MountRoots \cup {None}]
    /\ cview \in [Names -> MountRoots \cup {None}]
    /\ treeSeen \subseteq {TreeOf[s] : s \in Subvols}
    /\ mntServed \in BOOLEAN
    /\ redrawn \subseteq OldRootItems
    /\ srcMounted \in BOOLEAN /\ srcHeld \in BOOLEAN
    /\ fsNew \subseteq Subvols /\ rolled \subseteq Subvols
    /\ nsMnt \in [Names -> MountRoots \cup {None}]
    /\ hostMntMoved \in BOOLEAN
    /\ pRows \in [PlaceIds -> [ex : BOOLEAN, obj : Placeholders \cup {None},
                                gen : Nat]]
    /\ nextPlace \in 0..MaxPlaceIds

Up == run = "up"
\* The server answers (no outage).
Answering == srv = "up"
Idle == probe = NoProbe
\* The durable copy is kept only while a power loss can still come (it
\* changes nothing else, and freezing it keeps the state space small).
Track == powers < MaxPowerLosses

-----------------------------------------------------------------------------
(* Resolution: what a request reaches.                                     *)

\* open_by_handle_at of a row's handle: the live file with its inode
\* number, unless the handle's generation (if it carries one) differs.
Decode(row) ==
    LET c == {x \in Files : bState[x] = "alive" /\ InoOf[x] = row.hino
                            /\ (row.hgen = 0 \/ row.hgen = HGen(x))
                            /\ row.hep = hep}
    IN IF c = {} THEN None ELSE CHOOSE x \in c : TRUE

\* Phase 14: the live file with inode number i (opened by number, any
\* generation), where the backing can open by number (OpenByIno).
ByIno(i) ==
    LET c == {x \in Files : bState[x] = "alive" /\ InoOf[x] = i}
    IN IF c = {} \/ ~OpenByIno THEN None ELSE CHOOSE x \in c : TRUE

\* The decode's check that a subvolume found by tree id is below SOURCE
\* (the plan's slice S5b): one openat(fd, "..") from its root, on the
\* clone root's st_dev. Through the clone, ".." from a subvolume outside
\* SOURCE is ENOENT (fs/namei.c:follow_dotdot, path_connected's
\* is_subdir: the clone's root is not the superblock's;
\* kernel_facts_btrfs_subvol_test's B5), so a parent that opens is below
\* SOURCE; from one nested in a subvolume below SOURCE it is that
\* subvolume's directory, on another st_dev; either is ESTALE. The root of
\* the subvolume SOURCE is in is on SOURCE's own st_dev and is refused for
\* that: SOURCE's own ("self", served as the root directory, nodeid 1),
\* whose ".." through the clone is itself (follow_dotdot's in_root), or
\* one above SOURCE ("above"), whose ".." is ENOENT. A root caller's
\* open_by_handle_at makes no subtree check of its own
\* (fs/fhandle.c:may_decode_fh, Linux v6.18), and a subvolume's
\* generation is predictable from its uuid. "walk_crosses_subvols" accepts
\* a parent on another st_dev; "no_below_check" does not look;
\* "no_own_check" lets SOURCE's own subvolume through.
Below(s) ==
    \/ SubParent[s] = "src"
    \/ "no_below_check" \in SubvolBugs
    \/ /\ "walk_crosses_subvols" \in SubvolBugs
       /\ SubParent[s] \in Subvols /\ SubParent[SubParent[s]] = "src"
    \/ "no_own_check" \in SubvolBugs /\ SubParent[s] = "self"

\* The live subvolumes dcfs serves at nodeid r (one, but for
\* shared_nodeid): found by tree id, nothing stored, and below SOURCE.
SubAt(r) ==
    {s \in Subvols : bState[s] = "alive" /\ Servable(s) /\ SubId(s) = r
                    /\ Below(s)}

\* What a request on nodeid r that reaches the backing filesystem resolves
\* to (OpenNode: open_by_handle_at, then VerifyBackingIdentity): the removed
\* record's object, the row's object if its handle reaches one that
\* matches the row, or ESTALE; EIO, or with TransientEstale ESTALE, while
\* the server is out (nothing reached). Phase 14, without a row: the inode
\* found by number (its plan: "any request for an uncached nodeid resolves
\* through 14.2"). A subvolume's nodeid: the live subvolume with its tree
\* id, or ESTALE. A placeholder's nodeid: the placeholder its row was made
\* for (the stub is answered from the row), or ESTALE without one.
Resolve(r) ==
    IF r \in PlaceIds
    THEN IF ~pRows[r].ex THEN Estale
         ELSE IF ~Answering THEN IF TransientEstale THEN Estale ELSE Eio
         ELSE pRows[r].obj
    ELSE IF r \notin Ids
    THEN IF ~Answering THEN IF TransientEstale THEN Estale ELSE Eio
         ELSE IF SubAt(r) = {} THEN Estale
         ELSE CHOOSE s \in SubAt(r) : TRUE
    ELSE IF rec[r] # None THEN rec[r]
    ELSE IF ~rows[r].ex /\ ~(Target /\ OpenByIno /\ r \in Inos) THEN Estale
    ELSE IF ~Answering THEN IF TransientEstale THEN Estale ELSE Eio
    ELSE IF ~rows[r].ex THEN IF ByIno(r) # None THEN ByIno(r) ELSE Estale
    ELSE LET x == Decode(rows[r]) IN
         IF x = None THEN Estale
         ELSE IF BugSkipVerify \/ SameObject(rows[r], IdentOf(x)) THEN x
         ELSE Estale

\* What Resolve may answer for a request that reaches no object: ESTALE,
\* and EIO during an outage.
NotServed == IF Answering THEN {Estale} ELSE {Estale, Eio}

\* The generation of dcfs's reply to LOOKUP(r, "."), or 0 for ESTALE
\* (RequireAttr: no row). From the row (EntryFor); Phase 14, without a
\* row: the generation of the inode found by number; a subvolume's
\* nodeid: the live subvolume's derived generation; a placeholder's: its
\* row's.
DotAnswer(r) ==
    IF r \in PlaceIds THEN pRows[r].gen
    ELSE IF r \notin Ids
    THEN IF Answering /\ SubAt(r) # {}
         THEN SubGen(CHOOSE s \in SubAt(r) : TRUE) ELSE 0
    ELSE IF rows[r].ex THEN rows[r].fgen
    ELSE IF Target /\ r \in Inos /\ Answering /\ ByIno(r) # None
         THEN HGen(ByIno(r))
    ELSE 0

\* The kernel accepts an NFS handle: it holds a matching inode, or dcfs's
\* LOOKUP(".") reply carries the handle's generation.
Accepts(h) ==
    \/ kin[h.id].held /\ kin[h.id].gen = h.gen
    \/ DotAnswer(h.id) = h.gen

\* An object still exists.
Live(x) == bState[x] = "alive"

\* A name as dcfs's clone shows it: the host's mount there is not in it
\* (cview), so the directory it covers is served as itself.
Shown(n) == cview[n] = None

\* RMDIR, UNLINK or RENAME of the name n is refused with EBUSY: a mount is
\* on it in the mount namespace of the thread that makes the syscall
\* (fs/namei.c:vfs_rmdir, vfs_unlink and vfs_rename call
\* is_local_mountpoint, and fs/namespace.c:__is_local_mountpoint looks in
\* current->nsproxy's namespace, Linux v6.18;
\* kernel_facts_clone_test's C6). dcfs makes the syscall from the host's
\* namespace, so the host's mounts refuse it (mnt); with
\* "requests_in_private_ns" from the private namespace its start made,
\* which has a copy of the host's mounts of then and none made since
\* (nsMnt).
Blocked(n) ==
    IF "requests_in_private_ns" \in SubvolBugs THEN nsMnt[n] # None
    ELSE mnt[n] # None

\* A removal of the name n that was not Blocked: the host's mount on it, if
\* any, goes with it (fs/namei.c:vfs_rmdir and vfs_unlink call
\* detach_mounts, which detaches it in every namespace).
DetachHostMount(n) ==
    /\ mnt' = [mnt EXCEPT ![n] = None]
    /\ hostMntMoved' = (hostMntMoved \/ mnt[n] # None)

-----------------------------------------------------------------------------
(* Steps shared by the actions.                                            *)

\* An entry reply handing out nodeid r with generation g for x: the kernel
\* makes its inode (fuse_iget), keeps the one it has if the generation is
\* the same, and marks it bad if not.
Reply(r, g, x) ==
    /\ kin' = [kin EXCEPT ![r] = IF @.held /\ @.gen = g THEN @
                                 ELSE [held |-> TRUE, gen |-> g, obj |-> x]]
    /\ badMade' = (badMade \/ (kin[r].held /\ kin[r].gen # g))

\* An object nothing names and no removed record holds is freed (not a
\* subvolume Elsewhere, which no name of the directory holds). `bs` is the
\* step's own change of the objects' states.
Freed(bs) ==
    bState' = [o \in Objs |->
                 IF bs[o] = "alive" /\ ~Elsewhere(o)
                    /\ ~(\E n \in Names : bName'[n] = o)
                    /\ ~(\E r \in Ids : rec'[r] = o)
                 THEN "dead" ELSE bs[o]]

FileRowIds(rs) == {r \in Ids : rs[r].ex}

\* The row ReinstateInode gives back to a removed record's nodeid, for x
\* seen as i, with the nodeid's generation g: the birth time the probe saw.
ReinstatedRow(x, i, g) ==
    [FileRow(x, i, g) EXCEPT
       !.bt = Written(0, i, "reinstate_raw" \in BtimeBugs, TRUE)]

\* The nodeids whose removed record holds the object at inode number ino
\* (DirCacheFS::RemovedRecords::Holding). Its descriptor pins the object,
\* so no other live object has that number (Create, OobCreate): the
\* number alone is the object.
HeldAt(ino) == {k \in Ids : rec[k] # None /\ InoOf[rec[k]] = ino}

\* UpsertInode over rows rs, for an object seen as i (ghost x):
\* [rows, nextId, mints, id, rec], and ok FALSE if a bound stops it. With
\* no row matching, an object a removed record holds gets its row back
\* under the record's nodeid, and the record goes, as Relink's would (row
\* F1632; "relink_unrecorded_new_row" puts back a new row and nodeid).
Upsert(rs, i, x) ==
    IF Target
    THEN LET r == i.ino IN
         IF rs[r].ex /\ UpsertMatch(rs[r], i)
         THEN [ok |-> TRUE, rows |-> rs, nextId |-> nextId, mints |-> mints,
               id |-> r, rec |-> rec]
         ELSE [ok |-> TRUE, rows |-> [rs EXCEPT ![r] = FileRow(x, i, i.hgen)],
               nextId |-> nextId, mints |-> mints, id |-> r, rec |-> rec]
    ELSE LET m == {r \in FileRowIds(rs) : UpsertMatch(rs[r], i)}
             stale == {r \in FileRowIds(rs) : rs[r].ino = i.ino} \ m
             kept == [k \in Ids |-> IF k \in stale THEN NoRow ELSE rs[k]]
             live == FileRowIds(kept)
             r == IF BugRowIdFromMax
                  THEN IF live = {} THEN 1 ELSE Max(live) + 1
                  ELSE nextId
             g == IF BugGenFromId THEN r ELSE mints + 1
         IN IF m # {}
            THEN LET e == CHOOSE e \in m : TRUE IN
                 [ok |-> TRUE,
                  rows |-> [rs EXCEPT ![e].bt =
                              Written(@, i, "upsert_raw" \in BtimeBugs,
                                      "upsert_overwrite" \in BtimeBugs)],
                  nextId |-> nextId, mints |-> mints, id |-> e, rec |-> rec]
            ELSE IF HeldAt(i.ino) # {}
                    /\ "relink_unrecorded_new_row" \notin SubvolBugs
            THEN LET k == CHOOSE k \in HeldAt(i.ino) : TRUE IN
                 [ok |-> TRUE,
                  rows |-> [kept EXCEPT ![k] = ReinstatedRow(x, i, kin[k].gen)],
                  nextId |-> nextId, mints |-> mints, id |-> k,
                  rec |-> [rec EXCEPT ![k] = None]]
            ELSE [ok |-> r \in RowIds /\ (BugGenFromId \/ mints < MaxMints),
                  rows |-> IF r \in RowIds
                           THEN [kept EXCEPT ![r] = FileRow(x, i, g)]
                           ELSE kept,
                  nextId |-> Max({nextId, r + 1}),
                  mints |-> IF BugGenFromId THEN mints ELSE mints + 1,
                  id |-> r, rec |-> rec]

\* A resolve of a name that found x, seen as i: its row is found or made,
\* and its nodeid handed out (LookupOrPopulate, ResolveName, EntryFor,
\* ReplyEntry).
Record(i, x) ==
    LET u == Upsert(rows, i, x) IN
    /\ u.ok
    /\ rows' = u.rows /\ nextId' = u.nextId /\ mints' = u.mints
    /\ rec' = u.rec
    /\ Reply(u.id, u.rows[u.id].fgen, x)

\* A phase 1 marking rows R dirty: a durable commit (kSync) unless every
\* one of them already was.
MarkDirty(R) ==
    /\ dirty' = dirty \cup R
    /\ dur' = IF Track /\ ~(R \subseteq dirty)
              THEN [Durable EXCEPT !.dirty = dirty \cup R] ELSE dur

\* The rows of the object at a name, as dcfs's resolve of it finds them.
RowsOf(o) == {r \in FileRowIds(rows) : UpsertMatch(rows[r], IdentOf(o))}

-----------------------------------------------------------------------------
(* Requests.                                                               *)

\* The listing's btime compare (RecordChild) of row against probe i differs
\* from BtAgree's: under "record_child_raw" it compares the raw field.
ListingSplit(row, i) ==
    (IF "record_child_raw" \in BtimeBugs THEN row.bt = i.raw
     ELSE BtAgree(row.bt, i.bt))
    # BtAgree(row.bt, i.bt)

\* LOOKUP of n (or a READDIRPLUS entry): the probe, through one descriptor.
\* Every request that probes or mutates the backing waits out (or fails
\* during) a server outage: Answering.
Lookup(n) ==
    /\ Up /\ Idle /\ Answering /\ ~ProbeByName /\ Shown(n)
    /\ bName[n] \in Files
    /\ \E i \in Seen(bName[n]) :
         /\ Record(i, bName[n])
         /\ cmpSplit' = (cmpSplit \/ \E r \in FileRowIds(rows) :
                                        rows[r].ino = i.ino
                                        /\ ListingSplit(rows[r], i))
    /\ UNCHANGED <<bName, bState, dirty, dur, nfs, probe, run,
                   clean, countVars>>

\* LOOKUP of a subvolume at n (row F1346): nodeid and generation derived
\* from it (SubId, SubGen: its tree id and a hash of its uuid, or for an
\* all-zero uuid its otransid, read with BTRFS_IOC_GET_SUBVOL_INFO), its
\* attributes from its statx; nothing is stored. A tree id at or above
\* SubBase is refused with ENOTSUP: no reply.
SubLookup(n) ==
    /\ Up /\ Idle /\ Answering /\ Shown(n) /\ bName[n] \in Subvols
    /\ Servable(bName[n])
    /\ Reply(SubId(bName[n]), SubGen(bName[n]), bName[n])
    /\ UNCHANGED <<bName, bState, rows, nextId, dirty, dur, rec, nfs, mints,
                   probe, run, clean, countVars>>

\* The generation a new placeholder row gets: a random one (a fresh draw),
\* or with placeholder_fixed_gen 1 for every one.
PlaceGen == IF "placeholder_fixed_gen" \in SubvolBugs THEN 1 ELSE mints + 1

\* LOOKUP of a snapshot's placeholder at n (SetRefused with a
\* Placeholder): the nodeid and generation of its row, or a new row: the
\* next nodeid of the counter and a generation drawn (PlaceGen).
PlaceLookup(n) ==
    /\ Up /\ Idle /\ Answering /\ Shown(n) /\ bName[n] \in Placeholders
    /\ LET x == bName[n]
           had == {p \in PlaceIds : pRows[p].ex /\ pRows[p].obj = x}
       IN IF had # {}
          THEN LET p == CHOOSE p \in had : TRUE IN
               /\ Reply(p, pRows[p].gen, x)
               /\ UNCHANGED <<pRows, nextPlace, mints>>
          ELSE LET p == PlaceBase + nextPlace IN
               /\ nextPlace < MaxPlaceIds
               /\ "placeholder_fixed_gen" \in SubvolBugs \/ mints < MaxMints
               /\ pRows' = [pRows EXCEPT ![p] = [ex |-> TRUE, obj |-> x,
                                                 gen |-> PlaceGen]]
               /\ nextPlace' = nextPlace + 1
               /\ mints' = IF "placeholder_fixed_gen" \in SubvolBugs
                           THEN mints ELSE mints + 1
               /\ Reply(p, PlaceGen, x)
    /\ UNCHANGED <<bName, bState, rows, nextId, dirty, dur, rec, nfs,
                   probe, run, clean, countVars>>

\* LOOKUP of a name where the clone shows a mount (recursive_clone,
\* shared_propagation): dcfs serves another filesystem's root.
MountLookup(n) ==
    /\ Up /\ Idle /\ Answering /\ ~Shown(n)
    /\ mntServed' = TRUE
    /\ UNCHANGED <<bName, bState, rows, nextId, dirty, dur, rec, kin, nfs,
                   mints, probe, run, clean, countVars, badMade, mnt, cview,
                   treeSeen, redrawn, srcMounted, fsNew>>

\* CREATE (MKDIR, ...) of n: a new object, maybe on a recycled inode
\* number, probed and recorded (RecordNewChild).
Create(n) ==
    /\ Up /\ Idle /\ Answering /\ Shown(n) /\ bName[n] = None
    /\ \E o \in Files \ SwapObjs :
         /\ bState[o] = "unborn"
         /\ ~\E x \in Files : bState[x] = "alive" /\ InoOf[x] = InoOf[o]
         /\ bName' = [bName EXCEPT ![n] = o]
         /\ bState' = [bState EXCEPT ![o] = "alive"]
         /\ \E i \in Seen(o) : Record(i, o)
    /\ UNCHANGED <<dirty, dur, nfs, probe, run, clean,
                   countVars>>

\* UNLINK (RMDIR) of n: phase 1 marks its row dirty; the syscall; a removed
\* record holds the object if the kernel holds its nodeid (HoldForRemoval);
\* phase 3 deletes the row (the object has no link left). Not of a name
\* with a mount on it in the namespace dcfs makes the syscall from
\* (Blocked: EBUSY).
Unlink(n) ==
    /\ Up /\ Idle /\ Answering /\ Shown(n) /\ ~Blocked(n)
    /\ bName[n] \in Files
    /\ DetachHostMount(n)
    /\ LET o == bName[n]
           R == RowsOf(o)
       IN /\ MarkDirty(R)
          /\ bName' = [bName EXCEPT ![n] = None]
          /\ rec' = [r \in Ids |-> IF r \in R /\ kin[r].held THEN o
                                   ELSE rec[r]]
          /\ rows' = [r \in Ids |-> IF r \in R THEN NoRow ELSE rows[r]]
          /\ Freed(bState)
    /\ UNCHANGED <<nextId, kin, nfs, mints, probe, run, clean,
                   countVars, badMade>>

\* RENAME of n to a free name m: the object keeps its row and nodeid (not
\* of a name Blocked, as Unlink). A host's mount on n that is not Blocked
\* moves with the dentry to m (fs/namei.c:vfs_rename, d_move; Linux
\* v6.18).
Rename(n, m) ==
    /\ Up /\ Idle /\ Answering /\ n # m /\ Shown(n) /\ ~Blocked(n)
    /\ bName[n] \in Files /\ bName[m] = None
    /\ MarkDirty(RowsOf(bName[n]))
    /\ bName' = [bName EXCEPT ![m] = bName[n], ![n] = None]
    /\ mnt' = [mnt EXCEPT ![m] = mnt[n], ![n] = None]
    /\ hostMntMoved' = (hostMntMoved \/ mnt[n] # None)
    /\ UNCHANGED <<bState, rows, nextId, rec, kin, nfs, mints, probe, run,
                   clean, countVars, badMade>>

\* ESTALE the parent check confirms (ForgetIfGone asks the parent, by the
\* cached name, whether the object is gone). Abstracted: the check answers
\* only while the server answers; during an outage its lookups fail too, a
\* name that cannot be checked, and the row stays. A parent's own ESTALE is
\* "gone" only once its row was forgotten this way (OpenNode);
\* BugUnconfirmedEstale is the code before that, at depth two.
\* `named`: the cache has a name of the object. It may have none of a live one
\* at any moment (a crash's recovery drops the names of a dirty directory; the
\* one cached link of a file goes), and then there is nobody to ask, and the
\* row stays; "nameless_estale_believed" is the code before that.
\* Not modelled: the way up over several directories, each asked once.
Confirmed(r, named) ==
    /\ Resolve(r) = Estale
    /\ IF named THEN Answering \/ BugUnconfirmedEstale
       ELSE "nameless_estale_believed" \in SubvolBugs
\* The start's probe of a recovered row, whose names the recovery made unknown
\* or dropped (ForgetRecoveredIfGone): one that no unknown name holds goes, as
\* that is how every object looks that the crashed run removed. For a live
\* object that the backing cannot read just then that is wrong, and costs it
\* its nodeid ("recovered_nameless_unreadable";
\* limitations/ident_recovered_nameless).
ProbedGone(r) ==
    /\ Resolve(r) = Estale
    /\ Answering \/ "recovered_nameless_unreadable" \in Unassume

\* A request on nodeid r that reaches the backing filesystem (a refresh, an
\* open, ParentOf) and resolves to a confirmed ESTALE: the row goes
\* (ForgetStale). A request that is served changes nothing here, nor does
\* one that fails during an outage (EIO, or an unconfirmed ESTALE:
\* ForgetIfGone keeps the row), unless BugForgetOnError.
Access(r) ==
    /\ Up /\ Idle
    /\ kin[r].held \/ \E h \in nfs : h.id = r
    /\ rows[r].ex
    /\ \/ \E named \in BOOLEAN : Confirmed(r, named)
       \/ BugForgetOnError /\ Resolve(r) = Eio
    /\ rows' = [rows EXCEPT ![r] = NoRow]
    /\ UNCHANGED <<bName, bState, nextId, dirty, dur, rec, kin, nfs,
                   mints, probe, run, clean, countVars, badMade>>

\* The handles a client can build for the subvolumes elsewhere (outside
\* SOURCE, or nested in one below it), which dcfs never handed out: the
\* layout is fuse_encode_fh's, the nodeid follows from the tree id and the
\* generation from the uuid, both readable by anyone who can see the
\* subvolume (BTRFS_IOC_GET_SUBVOL_INFO, `btrfs subvolume show`).
Forged ==
    {[id |-> SubId(s), gen |-> SubGen(s), obj |-> s] :
       s \in {x \in Subvols : Elsewhere(x) /\ Servable(x)}}

\* The NFS client presents handle h (one it took, or one it built) and the
\* kernel holds no inode with its generation: LOOKUP(h.id, "."). dcfs
\* answers from the row (EntryFor; Phase 14 without a row: by inode
\* number, recording a row; a subvolume's nodeid: the live subvolume with
\* its tree id, below SOURCE, derived again). The kernel
\* makes its inode either way (fs/fuse/inode.c:fuse_get_dentry,
\* fs/fuse/dir.c:fuse_lookup_name, Linux v6.18) and then compares
\* generations.
DotLookup(h) ==
    /\ Up /\ Idle /\ h \in nfs \cup Forged
    /\ ~(kin[h.id].held /\ kin[h.id].gen = h.gen)
    /\ DotAnswer(h.id) # 0
    /\ IF h.id \in PlaceIds
       THEN /\ Reply(h.id, pRows[h.id].gen, pRows[h.id].obj)
            /\ UNCHANGED rows
       ELSE IF h.id \notin Ids
       THEN /\ Reply(h.id, DotAnswer(h.id), CHOOSE s \in SubAt(h.id) : TRUE)
            /\ UNCHANGED rows
       ELSE IF rows[h.id].ex
       THEN /\ Reply(h.id, rows[h.id].fgen, rows[h.id].obj)
            /\ UNCHANGED rows
       ELSE LET x == ByIno(h.id) IN
            /\ \E i \in Seen(x) :
                 rows' = [rows EXCEPT ![h.id] = FileRow(x, i, HGen(x))]
            /\ Reply(h.id, HGen(x), x)
    /\ UNCHANGED <<bName, bState, nextId, dirty, dur, rec, nfs,
                   mints, probe, run, clean, countVars>>

\* A request on nodeid r that reaches its object through an
\* identity-verified descriptor and stats it (every WriteAttrs caller on a
\* file row: RefreshAttrs, RefreshAttrsFromFd, FillHeldAttrs,
\* RecordNewLink, ReconcileAttrs): UpdateAttr writes the birth time
\* it saw. Not on a removed record's nodeid (its row is gone).
Refresh(r) ==
    /\ Up /\ Idle /\ Answering /\ rec[r] = None
    /\ kin[r].held \/ \E h \in nfs : h.id = r
    /\ rows[r].ex /\ Resolve(r) \in Files
    /\ \E i \in Seen(Resolve(r)) :
         rows' = [rows EXCEPT
                   ![r].bt = Written(rows[r].bt, i,
                                     "refresh_raw" \in BtimeBugs,
                                     "refresh_overwrite" \in BtimeBugs)]
    /\ UNCHANGED <<bName, bState, nextId, dirty, dur, rec, kin, nfs,
                   mints, probe, run, clean, countVars, badMade>>

\* Whether x has a name in the directory.
Named(x) == \E n \in Names : bName[n] = x

\* LINK of the object a removed record holds (rec[r], still alive, and
\* with no name: the model has no hard links, and Unlink takes an object's
\* only name) to a free name n (LinkRemoved, RecordRelinked,
\* ReinstateInode): its
\* row comes back with the nodeid's generation and the birth time a statx
\* of the held descriptor saw, and the removed record goes.
Relink(r, n) ==
    /\ Up /\ Idle /\ Answering /\ rec[r] # None /\ bState[rec[r]] = "alive"
    /\ ~rows[r].ex /\ bName[n] = None /\ ~Named(rec[r])
    /\ \E i \in Seen(rec[r]) :
         rows' = [rows EXCEPT ![r] = ReinstatedRow(rec[r], i, kin[r].gen)]
    /\ bName' = [bName EXCEPT ![n] = rec[r]]
    /\ rec' = [rec EXCEPT ![r] = None]
    /\ MarkDirty({r})
    /\ UNCHANGED <<bState, nextId, kin, nfs, mints, probe, run,
                   clean, countVars, badMade>>

\* The same LINK whose record fails after the linkat (RecordRelinked's
\* statx, probe or transaction; row F1632): the name holds the object,
\* the reply hands out r (whose inode the kernel holds already, with its
\* generation), and r keeps its removed record and no row. A later
\* resolve of n finds no row of the object: Upsert gives r its row back.
RelinkUnrecorded(r, n) ==
    /\ "relink_record_fails" \in Unassume
    /\ Up /\ Idle /\ Answering /\ rec[r] # None /\ bState[rec[r]] = "alive"
    /\ ~rows[r].ex /\ bName[n] = None /\ ~Named(rec[r])
    /\ bName' = [bName EXCEPT ![n] = rec[r]]
    /\ UNCHANGED <<bState, rows, nextId, dirty, dur, rec, kin, nfs, mints,
                   probe, run, clean, countVars, badMade>>

\* The NFS client gets a handle of an inode the kernel holds
\* (fuse_encode_fh: its nodeid and generation).
NfsTake(r) ==
    /\ Up /\ kin[r].held /\ Cardinality(nfs) < MaxHandles
    /\ nfs' = nfs \cup {[id |-> r, gen |-> kin[r].gen, obj |-> kin[r].obj]}
    /\ nfs' # nfs
    /\ UNCHANGED <<bName, bState, rows, nextId, dirty, dur, rec, kin,
                   mints, probe, run, clean, countVars, badMade>>

\* The rows once the kernel lets go of every nodeid (DESTROY: Destroy's
\* ForgetRecord of each removed record, before FinishRun):
\* Evict's, for every record at once. The probe sees the object whole
\* (IdentOf): the configurations with a failing LINK record have no
\* BtimeMayDrop.
LetGo ==
    [r \in Ids |->
       IF /\ rec[r] # None /\ Named(rec[r]) /\ Answering
          /\ "relink_unrecorded_evict_drops" \notin SubvolBugs
       THEN ReinstatedRow(rec[r], IdentOf(rec[r]), kin[r].gen)
       ELSE rows[r]]

\* The kernel evicts its inode for r (the last FORGET): a removed record
\* for it goes. One whose object a LINK named again without recording it
\* (RelinkUnrecorded; DirCacheFS::RemovedRecords' `named`) first gives r
\* its row back from a probe of the record's descriptor, dirty, as
\* RecordRelinked would have (row F1632: RecordNamedRemoved), so that a
\* handle of r still reaches the object; not while the server is out (the
\* probe fails, and the row stays gone), nor with
\* "relink_unrecorded_evict_drops".
Evict(r) ==
    /\ Up /\ kin[r].held
    /\ kin' = [kin EXCEPT ![r] = NoK]
    /\ rec' = IF r \in Ids THEN [rec EXCEPT ![r] = None] ELSE rec
    /\ IF /\ r \in Ids /\ rec[r] # None /\ Named(rec[r]) /\ Answering
          /\ "relink_unrecorded_evict_drops" \notin SubvolBugs
       THEN /\ \E i \in Seen(rec[r]) :
                 rows' = [rows EXCEPT
                            ![r] = ReinstatedRow(rec[r], i, kin[r].gen)]
            /\ MarkDirty({r})
       ELSE UNCHANGED <<rows, dirty, dur>>
    /\ UNCHANGED <<bName, nextId, nfs, mints,
                   probe, run, clean, countVars, badMade>>
    /\ Freed(bState)

\* A sync point empties the dirty set (ClearDirty, not durable by itself).
Sync ==
    /\ Up /\ Idle /\ dirty # {}
    /\ dirty' = {}
    /\ UNCHANGED <<bName, bState, rows, nextId, dur, rec, kin, nfs,
                   mints, probe, run, clean, countVars, badMade>>

\* A durable commit (a phase 1 elsewhere, the cache's durable point: an
\* fsync of its WAL, at a sync point or an FSYNC).
Persist ==
    /\ Up /\ Track /\ dur # Durable
    /\ dur' = Durable
    /\ UNCHANGED <<bName, bState, rows, nextId, dirty, rec, kin, nfs,
                   mints, probe, run, clean, countVars, badMade>>

-----------------------------------------------------------------------------
(* A probe by name (ProbeByName): the statx, then the handle and the       *)
(* generation in ProbeOrder, each read resolving the name again, with      *)
(* anything else between them. Not the code, which reads all of it through *)
(* one descriptor (Lookup).                                                *)

ProbeStat(n) ==
    /\ Up /\ Idle /\ Answering /\ ProbeByName /\ Shown(n)
    /\ bName[n] \in Files
    /\ \E i \in Seen(bName[n]) :
         probe' = [NoProbe EXCEPT !.n = n, !.st = bName[n],
                                  !.ino = InoOf[bName[n]],
                                  !.bt = i.bt, !.raw = i.raw, !.step = 1]
    /\ UNCHANGED <<bName, bState, rows, nextId, dirty, dur, rec, kin,
                   nfs, mints, run, clean, countVars, badMade>>

ProbeRead ==
    /\ Up /\ Answering /\ probe.step \in {1, 2}
    /\ LET x == bName[probe.n]
           handle == (probe.step = 1) = (ProbeOrder = "handle_first")
           p == IF handle
                THEN [probe EXCEPT !.hino = InoOf[x], !.hgen = HGen(x)]
                ELSE [probe EXCEPT !.gen = VGen(x)]
       IN IF x \notin Files
          THEN \* The name vanished (ENOENT): nothing is recorded.
               /\ probe' = NoProbe
               /\ UNCHANGED <<rows, nextId, mints, kin, badMade, rec>>
          ELSE IF probe.step = 1
          THEN /\ probe' = [p EXCEPT !.step = 2]
               /\ UNCHANGED <<rows, nextId, mints, kin, badMade, rec>>
          ELSE /\ probe' = NoProbe
               /\ Record([ino |-> p.ino, hino |-> p.hino,
                                   hgen |-> p.hgen, hep |-> hep,
                                   gen |-> p.gen, bt |-> p.bt,
                                   raw |-> p.raw], probe.st)
    /\ UNCHANGED <<bName, bState, dirty, dur, nfs, run, clean,
                   countVars>>

-----------------------------------------------------------------------------
(* Changes behind dcfs's back (OutOfBand), while it runs or not.           *)

\* Not of a directory the host has a mount on (EBUSY, as Unlink); one the
\* clone has a copy of a mount on loses it (fs/namei.c:vfs_rmdir calls
\* fs/mount.h:detach_mounts, Linux v6.18). Not of a subvolume another
\* subvolume is nested in (fs/btrfs/inode.c:may_destroy_subvol answers
\* ENOTEMPTY while a root ref of it is left, Linux v6.18).
OobUnlink(n) ==
    /\ OutOfBand /\ bName[n] # None /\ mnt[n] = None
    /\ ~\E s \in Subvols : SubParent[s] = bName[n]
    /\ bName' = [bName EXCEPT ![n] = None]
    /\ cview' = [cview EXCEPT ![n] = None]
    /\ UNCHANGED <<rows, nextId, dirty, dur, rec, kin, nfs, mints,
                   probe, run, clean, countVars, badMade, mnt, treeSeen,
                   mntServed, redrawn, srcMounted, fsNew>>
    /\ Freed(bState)

\* No subvolume had o's tree id before o: none made before it on its tree
\* id (deleted, or taken back by a power loss, which leaves it dead).
ZeroFirstOnTree(o) ==
    \A x \in Subvols \ {o} : TreeOf[x] = TreeOf[o] => bState[x] = "unborn"

\* A new object at n, maybe on a recycled inode number, or a subvolume
\* (btrfs subvolume create or snapshot), maybe on the tree id of one that
\* was deleted: never one live when its superblock opened or handed out
\* since (fs/btrfs/disk-io.c:btrfs_get_free_objectid only counts up, from
\* above the highest objectid in the root tree at mount:
\* fs/btrfs/disk-io.c:init_tree_roots, Linux v6.18), and dcfs's clone
\* keeps the superblock open while it runs; Unassume's
\* "tree_reuse_while_up" takes that back. The kernel draws a random uuid
\* for every subvolume it makes (fs/btrfs/ioctl.c:create_subvol,
\* fs/btrfs/transaction.c:create_pending_snapshot, Linux v6.18): one with
\* an all-zero uuid (ZeroUuid) is not one either kernel or btrfs-progs
\* makes in a filesystem that exists: btrfs-progs leaves one with the
\* filesystem, on tree 5 (mkfs.btrfs v3.12 to v4.15, btrfs-convert before
\* v6.10) and on btrfs-convert's image subvolume (before v6.10), and only
\* the image subvolume can be below SOURCE (formal/README.md, "The
\* identity model"). It can still appear at a name at any time, moved in
\* from elsewhere in its filesystem, but its tree id had no subvolume
\* before it (ZeroFirstOnTree); Unassume's "zero_uuid_later" takes that
\* back.
OobCreate(n) ==
    /\ OutOfBand /\ bName[n] = None
    /\ \E o \in Objs \ SwapObjs :
         /\ bState[o] = "unborn"
         /\ o \in Files =>
              ~\E x \in Files : bState[x] = "alive" /\ InoOf[x] = InoOf[o]
         /\ o \in Subvols =>
              /\ SubParent[o] = "src"
              /\ TreeOf[o] \notin LiveTrees
              /\ Up /\ "tree_reuse_while_up" \notin Unassume
                   => TreeOf[o] \notin treeSeen
              /\ o \in ZeroUuid /\ "zero_uuid_later" \notin Unassume
                   => ZeroFirstOnTree(o)
         /\ bName' = [bName EXCEPT ![n] = o]
         /\ bState' = [bState EXCEPT ![o] = "alive"]
         /\ treeSeen' = IF o \in Subvols THEN treeSeen \cup {TreeOf[o]}
                        ELSE treeSeen
         \* fs/btrfs/ioctl.c:create_subvol (Linux v6.18) ends the
         \* transaction without committing it, so a power loss can take
         \* the create back (and an uncommitted rename that moved a
         \* subvolume in).
         /\ fsNew' = IF o \in Subvols THEN fsNew \cup {o}
                     ELSE fsNew
    /\ UNCHANGED <<rows, nextId, dirty, dur, rec, kin, nfs, mints,
                   probe, run, clean, countVars, badMade, mnt, cview,
                   mntServed, redrawn, srcMounted>>

\* Not of a directory the host has a mount on (EBUSY, as Unlink). Shown(n)
\* leaves out a directory only the clone has a mount on, which the host
\* can rename: cview is NoMounts unless SubvolBugs holds "recursive_clone"
\* or "shared_propagation", and there MountLookup(n) can already serve the
\* mount before any rename, so the rename adds no counterexample.
OobRename(n, m) ==
    /\ OutOfBand /\ n # m /\ bName[n] # None /\ bName[m] = None
    /\ mnt[n] = None /\ Shown(n)
    /\ bName' = [bName EXCEPT ![m] = bName[n], ![n] = None]
    /\ UNCHANGED <<bState, rows, nextId, dirty, dur, rec, kin, nfs,
                   mints, probe, run, clean, countVars, badMade, mntVars,
                   fsNew>>

\* The host mounts another filesystem on the directory at n, or unmounts
\* it. dcfs makes its clone in a mount namespace whose mounts it made
\* private first (russ's answer to the plan's Q1, 2026-12-15), so neither
\* reaches the clone on any kernel: a private mount has no peer group, so
\* neither has its clone (fs/pnode.c:change_mnt_propagation,
\* fs/namespace.c:clone_mnt, Linux v6.18; kernel_facts_clone_test's
\* InAPrivateNamespaceAHostMountReachesNoCopyAndNoClone). With
\* shared_propagation (no private namespace and no mount_setattr) the
\* clone is a peer of the host's mount (clone_mnt copies mnt_group_id) and
\* both do while dcfs runs; with clone_then_private (open_tree in the
\* host's namespace, then mount_setattr) they do between the two on Linux
\* 6.15, which the model takes: fs/pnode.h:IS_MNT_NEW at v6.15 no longer
\* counts a mount in an anonymous namespace as new, and
\* fs/pnode.c:need_secondary skips one only from v6.16 (the plan's C4;
\* kernel_facts_clone_test asserts it by release).
Propagates == (Up /\ "shared_propagation" \in SubvolBugs) \/ run = "cloning"
OobMount(n) ==
    /\ OutOfBand /\ bName[n] # None /\ mnt[n] = None
    /\ \E m \in MountRoots \ {mnt[x] : x \in Names} :
         /\ mnt' = [mnt EXCEPT ![n] = m]
         /\ cview' = IF Propagates THEN [cview EXCEPT ![n] = m] ELSE cview
    /\ UNCHANGED <<bName, bState, rows, nextId, dirty, dur, rec, kin, nfs,
                   mints, probe, run, clean, countVars, badMade, treeSeen,
                   mntServed, redrawn, srcMounted, fsNew>>

OobUmount(n) ==
    /\ OutOfBand /\ mnt[n] # None
    /\ mnt' = [mnt EXCEPT ![n] = None]
    /\ cview' = IF Propagates THEN [cview EXCEPT ![n] = None] ELSE cview
    /\ UNCHANGED <<bName, bState, rows, nextId, dirty, dur, rec, kin, nfs,
                   mints, probe, run, clean, countVars, badMade, treeSeen,
                   mntServed, redrawn, srcMounted, fsNew>>

\* The host unmounts SOURCE's own mount, or mounts it again (modelled only
\* where the host's mount table is, MountRoots not empty). A mount below
\* it keeps it busy (fs/namespace.c:do_umount, Linux v6.18, refuses with
\* EBUSY while fs/pnode.c:propagate_mount_busy finds a child or a
\* reference beyond the expected ones; a lazy umount, MNT_DETACH, is not
\* modelled), and so does dcfs's descriptor on it (srcHeld, a reference
\* to the mount). dcfs's clone is another mount and does not make
\* SOURCE's busy (row F1346 step (b)(i) pins that).
SourceUmount ==
    /\ OutOfBand /\ MountRoots # {} /\ srcMounted
    /\ mnt = NoMounts /\ ~srcHeld
    /\ srcMounted' = FALSE
    /\ UNCHANGED <<bName, bState, rows, nextId, dirty, dur, rec, kin, nfs,
                   mints, probe, run, clean, countVars, badMade, mnt, cview,
                   treeSeen, mntServed, redrawn, fsNew>>

SourceMount ==
    /\ OutOfBand /\ ~srcMounted
    /\ srcMounted' = TRUE
    /\ UNCHANGED <<bName, bState, rows, nextId, dirty, dur, rec, kin, nfs,
                   mints, probe, run, clean, countVars, badMade, mnt, cview,
                   treeSeen, mntServed, redrawn, fsNew>>

-----------------------------------------------------------------------------
(* Runs.                                                                   *)

\* The kernel's mount goes (a new one holds no inode) and dcfs's memory
\* (removed records, a probe in flight) with it, and so do its
\* descriptors: an exiting process's files are closed
\* (fs/file.c:exit_files, Linux v6.18), the one on SOURCE's mount among
\* them.
Reset ==
    /\ kin' = [r \in AllIds |-> NoK]
    /\ rec' = [r \in Ids |-> None]
    /\ probe' = NoProbe
    /\ run' = "down"
    /\ srcHeld' = FALSE

\* The descriptor a start takes on SOURCE's own mount, as opened in the
\* caller's mount namespace (russ, 2026-12-10: "Keep it. Hold a descriptor
\* on the original mount."), unless no_source_hold leaves it out.
TakeHold == srcHeld' = ("no_source_hold" \notin SubvolBugs)

\* The daemon dies: the database keeps what it committed.
Crash ==
    /\ Up /\ crashes < MaxCrashes
    /\ Reset /\ clean' = FALSE /\ crashes' = crashes + 1
    /\ bName' = bName /\ Freed(bState)
    /\ UNCHANGED <<rows, nextId, dirty, dur, nfs, mints, powers,
                   wipes, badMade>>

\* A power loss: the database rolls back to its last durable commit, and
\* btrfs takes back any of the subvolume creates it had not committed
\* (fsNew; row F1416), which then never were: their names go and so do
\* they. Not one with a mount on its directory (the model does not carry
\* the host's mounts across the creates it takes back). The other changes
\* the backing loses are dcfs.tla's crash states.
PowerLoss ==
    /\ Up /\ powers < MaxPowerLosses
    /\ Reset /\ clean' = FALSE /\ powers' = powers + 1
    /\ rows' = dur.rows /\ nextId' = dur.nextId
    /\ dirty' = dur.dirty
    /\ pRows' = dur.pRows /\ nextPlace' = dur.nextPlace
    /\ \E R \in SUBSET {s \in fsNew :
                          bState[s] = "alive"
                          /\ \A n \in Names : bName[n] = s => mnt[n] = None} :
         /\ bName' = [n \in Names |-> IF bName[n] \in R THEN None
                                      ELSE bName[n]]
         /\ rolled' = rolled \cup R
    /\ fsNew' = {}
    /\ Freed(bState)
    /\ UNCHANGED <<dur, nfs, mints, crashes, wipes, badMade>>

\* DESTROY and FinishRun: the sync point, a checkpoint, the clean flag.
Stop ==
    /\ Up /\ Idle
    /\ Reset /\ clean' = TRUE /\ dirty' = {}
    /\ rows' = LetGo
    /\ dur' = IF Track THEN [Durable EXCEPT !.dirty = {}, !.rows = LetGo]
              ELSE dur
    /\ bName' = bName /\ Freed(bState)
    /\ UNCHANGED <<nextId, nfs, mints, countVars, badMade>>

\* The cache database is deleted while dcfs is stopped.
Wipe ==
    /\ run = "down" /\ wipes < MaxWipes
    /\ rows' = [r \in Ids |-> NoRow] /\ nextId' = 1
    /\ dirty' = {}
    /\ pRows' = NoPRows /\ nextPlace' = 0
    /\ dur' = IF Track THEN FreshDurable ELSE dur
    /\ clean' = TRUE /\ wipes' = wipes + 1
    /\ dbSid' = 0 /\ dbRootBt' = 0 /\ dbRootOf' = 0
    /\ dbAt' = [fs |-> 0, mnt |-> 0]
    /\ UNCHANGED <<bName, bState, rec, kin, nfs, mints, probe, run, crashes,
                   powers, badMade, sid, srv, hep, swaps, outages, rootBt,
                   cmpSplit>>

\* A start's clone of the backing's mount (row F1346), and the tree ids
\* btrfs knows: its superblock may have been opened again since the last
\* run. If it was, the root item of each live subvolume an older kernel
\* wrote that the kernel has not written back since is read again with a
\* new random uuid (fs/btrfs/root-tree.c:btrfs_read_root_item, Linux
\* v6.18): any subset of them, since a run may have written some back
\* (fs/btrfs/root-tree.c:btrfs_update_root); once each at most.
NewClone ==
    /\ cview' = Clone(mnt)
    /\ treeSeen' = LiveTrees
    /\ \E R \in SUBSET {s \in OldRootItems \ redrawn : bState[s] = "alive"} :
         redrawn' = redrawn \cup R
    /\ nsMnt' = NsCopy(mnt)
    /\ UNCHANGED <<mnt, mntServed, srcMounted, hostMntMoved>>

\* The run the start begins: serving, or with clone_then_private first
\* the window until its mount_setattr (MadePrivate).
Started ==
    run' = IF "clone_then_private" \in SubvolBugs THEN "cloning" ELSE "up"

\* ... the mount_setattr that makes the clone private: the window ends.
MadePrivate == run = "cloning" /\ run' = "up"

\* The start's check of the backing (main.cc after ProbeRoot) with
\* root probe p: the identity the database recorded (or none), and the
\* root's birth time agrees with the root row's.
RootChecked(p) ==
    /\ dbSid \in {0, sid}
    /\ "root_no_btime" \in BtimeBugs \/ BtAgree(dbRootBt, p.bt)

\* On a network backing the root alone does not tell two backings apart
\* (SameIdentity): something of the cache has to be found as it was left.
\* What the last start served (dbAt.mnt), still mounted, on the same boot,
\* is that by construction: a swap or a power loss needs another mount.
Network == SwapObjs # {}
Here == IF Network THEN [fs |-> swaps, mnt |-> swaps + powers]
        ELSE [fs |-> 0, mnt |-> 0]
\* A row's object, opened by its handle (Opened: ESTALE says no more than
\* that the server did not give it, as open_by_handle_at has that errno for
\* any failure of the decode but ENOMEM, a GETATTR's EIO too,
\* fs/fhandle.c:do_handle_to_path, v6.12 and v6.18), still has the change
\* time of the row. dcfs records an object's change time after each change
\* of its own (its phase 3), and nothing else changes one while it serves
\* alone. No other object has it (as random generations: a clock's tick,
\* taken as never shared), but in a copy of the filesystem.
Opened(r) == Answering /\ Decode(rows[r]) # None
Unchanged(r) ==
    LET x == Decode(rows[r]) IN
    /\ Opened(r)
    /\ \/ x = rows[r].obj
       \/ "copied_change_time" \in Unassume
       \/ "handle_alone_proves" \in SubvolBugs
\* The same of the root; `current`: its row's attributes are.
RootUnchanged(current) ==
    /\ current
    /\ dbAt.fs = swaps \/ "copied_change_time" \in Unassume
\* The rows the start may try after the root: attributes current (any
\* subset of the rows: MayTry) and no dirty mark, since a dirty row's object
\* may have changed after the row was last durable. So no file open for
\* writing or mapped: its attributes are unknown, and its row dirty.
MayTry == {r \in Ids : rows[r].ex /\ r \notin dirty}
\* After an orderly stop the root's attributes are what dcfs recorded last.
RootMayBeCurrent == IF clean THEN {TRUE} ELSE BOOLEAN
\* No object to try, so nothing of the cache is known to be right.
NothingToTry(current, tried) == ~current /\ tried = {}
Proven(current, tried) ==
    \/ ~Network \/ dbSid = 0
    \/ "root_alone_proves" \in SubvolBugs
    \/ dbAt.mnt = Here.mnt
    \/ RootUnchanged(current)
    \/ \E r \in tried : Unchanged(r)
    \/ "unproven_kept" \in SubvolBugs /\ NothingToTry(current, tried)

\* Otherwise the start says one of three things. That the cache is another
\* backing's, only if something shows it: the root's current row, or an
\* object that opened, has another change time than SOURCE's (the
\* administrator then deletes the database) ...
CallsAnother(current, tried) ==
    /\ ~Proven(current, tried)
    /\ \/ current
       \/ \E r \in tried : Opened(r) \/ "estale_is_another" \in SubvolBugs
\* ... or that nothing opened, so that the server may only be out (the
\* administrator starts again once it answers) ...
NoAnswer(current, tried) ==
    /\ ~Proven(current, tried) /\ ~CallsAnother(current, tried)
    /\ tried # {}
\* ... or, with nothing to try, it takes a cold cache itself.
GoesCold(current, tried) ==
    ~Proven(current, tried) /\ NothingToTry(current, tried)

\* The start (Startup): the backing's identity is the one the
\* database recorded (or a new database records it), and the root row is
\* written from the root's probe (UpsertRoot); RecoverDirty empties
\* the dirty set, StartRun's commit is durable, and after an unclean
\* shutdown every row that was dirty is probed by handle
\* (ProbeRecoveredRows) and goes if it is taken for gone
\* (ProbedGone; no removed record exists yet, so a live object is a named
\* one: no nlink-0
\* case).
Start ==
    /\ run = "down" /\ srcMounted /\ TakeHold
    /\ \E p \in RootSeen :
         /\ BugNoSourceCheck \/ RootChecked(p)
         /\ dbRootBt' = Written(dbRootBt, p, "root_raw" \in BtimeBugs,
                                "root_overwrite" \in BtimeBugs)
    /\ \/ BugNoSourceCheck
       \/ \E current \in RootMayBeCurrent, tried \in SUBSET MayTry :
            Proven(current, tried)
    /\ dbRootOf' = rootBt /\ dbAt' = Here
    /\ Started /\ clean' = FALSE /\ dbSid' = sid
    /\ dirty' = {}
    /\ dur' = IF Track THEN [Durable EXCEPT !.dirty = {}] ELSE dur
    /\ rows' = IF clean THEN rows
               ELSE [r \in Ids |->
                       IF r \in dirty /\ rows[r].ex
                          /\ ProbedGone(r)
                       THEN NoRow ELSE rows[r]]
    /\ NewClone
    /\ UNCHANGED <<bName, bState, nextId, rec, kin, nfs, mints,
                   probe, countVars, badMade, sid, srv, hep, swaps, outages,
                   rootBt, cmpSplit>>

\* A start with a cold cache (root probe p), in place of the old one. The
\* start that refused opened SOURCE as any start does; the model goes on to
\* the administrator's next, cold start (run' = "up"), which takes the hold
\* too. (Not a Wipe: no bound, since refusing is the only way on.)
FreshStart(p) ==
    /\ run = "down" /\ srcMounted /\ ~BugNoSourceCheck
    /\ TakeHold
    /\ dbRootBt' = Written(0, p, "root_raw" \in BtimeBugs, TRUE)
    /\ dbRootOf' = rootBt /\ dbAt' = Here
    /\ Started /\ clean' = FALSE /\ dbSid' = sid
    /\ rows' = [r \in Ids |-> NoRow] /\ nextId' = 1
    /\ dirty' = {}
    /\ pRows' = NoPRows /\ nextPlace' = 0
    /\ dur' = IF Track THEN FreshDurable ELSE dur
    /\ NewClone
    /\ UNCHANGED <<bName, bState, rec, kin, nfs, mints, probe, countVars,
                   badMade, sid, srv, hep, swaps, outages, rootBt, cmpSplit>>
SomeStart(Says(_, _)) ==
    \E current \in RootMayBeCurrent, tried \in SUBSET MayTry :
        Says(current, tried)

\* The start finds another backing's identity (Migrate: the database's
\* source identity, a UUID or for a network backing only f_type, then the
\* root row's handle, and its birth time where it has one) or another
\* change time, and refuses; the administrator deletes the database, which
\* is always safe, and starts again with a cold cache.
StartRefused ==
    \E p \in RootSeen :
        /\ ~RootChecked(p) \/ SomeStart(CallsAnother)
        /\ FreshStart(p)
\* No object opened. The refusal changes nothing, so an administrator who
\* waits and starts again is a step of its own (Start); this is the one who
\* finds another export mounted and deletes the database.
StartUnanswered ==
    \E p \in RootSeen : SomeStart(NoAnswer) /\ FreshStart(p)
\* Nothing of the cache is known to be right: the start replaces it.
StartCold ==
    \E p \in RootSeen : SomeStart(GoesCold) /\ FreshStart(p)

-----------------------------------------------------------------------------
(* The server of a network backing.                                        *)

\* The backing is replaced by another one (SwapBName: another server, or
\* another filesystem exported in its place) whose objects may have the
\* same inode numbers and generations as this one's, hence byte-identical
\* handles (two filesystems under one fsid number; a replica). On NFS such
\* handles come with a byte-identical root handle (SameIdentity); a backing
\* with another root handle has other handle bytes everywhere, so giving
\* it colliding ones (MC_ident_net.cfg) is the worst case for the start's
\* root check. This one's objects are out of reach from then on (dead, for
\* dcfs). Between runs, or (SwapWhileUp) while dcfs runs. Not while the
\* host has a mount below: mnt names directories of the backing replaced,
\* which the model does not carry across (no configuration has both).
Swap ==
    /\ swaps < MaxSwaps /\ SwapObjs # {}
    /\ ~Up \/ SwapWhileUp
    /\ mnt = NoMounts
    /\ bName' = SwapBName
    /\ bState' = [o \in Objs |->
                    IF o \in SwapObjs THEN "alive"
                    ELSE IF bState[o] = "alive" THEN "dead" ELSE bState[o]]
    /\ sid' = IF SameIdentity THEN sid ELSE 3 - sid
    /\ rootBt' = IF SwapRootBt = "other" /\ "btime" \in Evidence
                 THEN rootBt + 1 ELSE rootBt
    /\ swaps' = swaps + 1
    /\ UNCHANGED <<rows, nextId, dirty, dur, rec, kin, nfs, mints,
                   probe, run, clean, countVars, badMade, dbSid, srv, hep,
                   outages, dbRootBt, dbRootOf, dbAt, cmpSplit>>

\* A server outage: requests that reach the backing get EIO (soft mount)
\* or wait (hard mount) until ServerUp; a server with volatile handles
\* comes back with new handle bytes for every object.
ServerDown ==
    /\ Answering /\ outages < MaxOutages
    /\ srv' = "down" /\ outages' = outages + 1
    /\ UNCHANGED <<bName, bState, rows, nextId, dirty, dur, rec, kin,
                   nfs, mints, probe, run, clean, countVars, badMade, sid,
                   dbSid, hep, swaps, rootVars, cmpSplit>>

ServerUp ==
    /\ ~Answering
    /\ srv' = "up"
    /\ hep' = IF VolatileHandles THEN hep + 1 ELSE hep
    /\ UNCHANGED <<bName, bState, rows, nextId, dirty, dur, rec, kin,
                   nfs, mints, probe, run, clean, countVars, badMade, sid,
                   dbSid, swaps, outages, rootVars, cmpSplit>>

\* A write of the root row's attributes (RefreshAttrs of
\* kRootInode, a GETATTR of /: through OpenRoot, no
\* VerifyBackingIdentity), from the root's probe: UpdateAttr, as
\* Refresh.
RefreshRoot ==
    /\ Up /\ Idle /\ Answering
    /\ \E p \in RootSeen :
         dbRootBt' = Written(dbRootBt, p, "refresh_raw" \in BtimeBugs,
                             "refresh_overwrite" \in BtimeBugs)
    /\ dbRootOf' = rootBt
    /\ UNCHANGED <<bName, bState, rows, nextId, dirty, dur, rec, kin,
                   nfs, mints, probe, run, clean, countVars, badMade, netVars,
                   rootBt, dbAt, cmpSplit>>

-----------------------------------------------------------------------------

Init ==
    /\ bName = InitBName
    /\ bState = [o \in Objs |->
                   IF (\E n \in Names : InitBName[n] = o) \/ Elsewhere(o)
                   THEN "alive" ELSE "unborn"]
    /\ rows = [r \in Ids |-> NoRow]
    /\ nextId = 1
    /\ dirty = {}
    /\ pRows = NoPRows /\ nextPlace = 0
    /\ dur = Durable
    /\ rec = [r \in Ids |-> None]
    /\ kin = [r \in AllIds |-> NoK]
    /\ nfs = {}
    /\ mints = 0
    /\ probe = NoProbe
    /\ run = "up"
    /\ clean = FALSE
    /\ crashes = 0 /\ powers = 0 /\ wipes = 0
    /\ badMade = FALSE
    /\ sid = 1 /\ dbSid = 1
    /\ srv = "up" /\ hep = 0
    /\ swaps = 0 /\ outages = 0
    \* A birth time no file has; the database is populated (dbSid = sid).
    /\ rootBt = IF "btime" \in Evidence THEN MaxGen + 1 ELSE 0
    /\ dbRootBt = rootBt /\ dbRootOf = rootBt
    /\ dbAt = [fs |-> 0, mnt |-> 0]
    /\ cmpSplit = FALSE
    /\ mnt = InitMnt /\ cview = Clone(InitMnt)
    /\ treeSeen = LiveTrees
    /\ mntServed = FALSE
    /\ redrawn = {}
    /\ srcMounted = TRUE
    \* The run at Init has started, so it took the hold as Start does.
    /\ srcHeld = ("no_source_hold" \notin SubvolBugs)
    /\ fsNew = {} /\ rolled = {}
    /\ nsMnt = NsCopy(InitMnt) /\ hostMntMoved = FALSE

\* The actions that leave the server, the backing's identity, the root,
\* the mounts, the backing's power loss and dcfs's hold on SOURCE alone
\* (netVars, rootVars, mntVars, fsVars, srcHeld), and those that do not:
\* the hold is taken by a start and dropped with the process (Reset).
Next ==
    \/ /\ \/ \E n \in Names : SubLookup(n) \/ Create(n) \/ ProbeStat(n)
          \/ \E r \in AllIds : NfsTake(r) \/ Evict(r)
          \/ \E r \in Ids : Access(r) \/ Refresh(r)
          \/ \E r \in Ids, n \in Names : Relink(r, n) \/ RelinkUnrecorded(r, n)
          \/ \E h \in nfs \cup Forged : DotLookup(h)
          \/ ProbeRead \/ Sync \/ Persist
       /\ UNCHANGED <<netVars, rootVars, cmpSplit, mntVars, fsVars, srcHeld,
                      nsVars, placeVars>>
    \/ /\ \E n \in Names : PlaceLookup(n)
       /\ UNCHANGED <<netVars, rootVars, cmpSplit, mntVars, fsVars, srcHeld,
                      nsVars>>
    \/ /\ \/ \E n \in Names : Unlink(n)
          \/ \E n, m \in Names : Rename(n, m)
       /\ UNCHANGED <<netVars, rootVars, cmpSplit, cview, treeSeen, mntServed,
                      redrawn, srcMounted, fsVars, srcHeld, nsMnt, placeVars>>
    \/ /\ Crash \/ Stop
       /\ UNCHANGED <<netVars, rootVars, cmpSplit, mntVars, fsVars, nsVars,
                      placeVars>>
    \/ /\ PowerLoss
       /\ UNCHANGED <<netVars, rootVars, cmpSplit, mntVars, nsVars>>
    \/ /\ \E n \in Names : Lookup(n)
       /\ UNCHANGED <<netVars, rootVars, mntVars, fsVars, srcHeld, nsVars,
                      placeVars>>
    \/ /\ \/ \E n \in Names : OobUnlink(n) \/ OobCreate(n) \/ OobMount(n)
                              \/ OobUmount(n) \/ MountLookup(n)
          \/ \E n, m \in Names : OobRename(n, m)
          \/ SourceUmount \/ SourceMount
       /\ UNCHANGED <<netVars, rootVars, cmpSplit, rolled, srcHeld, nsVars,
                      placeVars>>
    \/ /\ Start /\ UNCHANGED <<fsVars, placeVars>>
    \/ /\ \/ StartRefused \/ StartUnanswered \/ StartCold
       /\ UNCHANGED fsVars
    \/ /\ MadePrivate
       /\ UNCHANGED <<bName, bState, rows, nextId, dirty, dur, rec, kin, nfs,
                      mints, probe, clean, countVars, badMade, netVars,
                      rootVars, cmpSplit, mntVars, fsVars, srcHeld, nsVars,
                      placeVars>>
    \/ /\ Wipe /\ UNCHANGED <<mntVars, fsVars, srcHeld, nsVars>>
    \/ /\ \/ Swap \/ ServerDown \/ ServerUp \/ RefreshRoot
       /\ UNCHANGED <<mntVars, fsVars, srcHeld, nsVars, placeVars>>

Spec == Init /\ [][Next]_vars

-----------------------------------------------------------------------------
(* Properties.                                                             *)

\* The references to dcfs's nodeids held outside it: the kernel's inodes
\* (this mount) and the NFS client's handles (across mounts).
Refs == {[id |-> r, gen |-> kin[r].gen, obj |-> kin[r].obj] :
           r \in {s \in AllIds : kin[s].held}} \cup nfs

\* (1) One (nodeid, generation) never stands for two objects: dcfs never
\* hands out a pair the kernel or an NFS client holds for another object.
OneHandleOneObject ==
    \A h1, h2 \in Refs : h1.id = h2.id /\ h1.gen = h2.gen => h1.obj = h2.obj

\* ... and a nodeid the kernel holds resolves to the object it was handed
\* out for, or to ESTALE (EIO during a server outage): never to another.
HeldResolvesToItsObject ==
    Up => \A r \in AllIds :
            kin[r].held => Resolve(r) \in {kin[r].obj} \cup NotServed

\* ... nor does a handle the kernel accepts.
HandlesResolveToTheirObject ==
    Up => \A h \in nfs : Accepts(h) => Resolve(h.id) \in {h.obj} \cup NotServed

\* The start tells no administrator that the cache of the backing it is
\* over is another's, whatever the server answers: that is what makes them
\* delete a good cache. Of the state a start would find, so that no history
\* is kept of what one said.
RightSourceNotCalledAnother ==
    (Network /\ run = "down" /\ dbSid # 0 /\ dbAt.fs = swaps) =>
        ~SomeStart(CallsAnother)

\* (2) ESTALE exactly when gone or replaced: a handle of an object that
\* still exists is accepted and reaches it (once the server answers) ...
ServedWhileLive ==
    (Up /\ Idle /\ Answering) => \A h \in nfs : Live(h.obj) =>
                                   Accepts(h) /\ Resolve(h.id) = h.obj

\* ... in particular a subvolume's, across wipes and power losses (row
\* F1346: nothing is stored), where ServedWhileLive is not listed for
\* files ...
SubvolServedWhileLive ==
    (Up /\ Idle /\ Answering) =>
      \A h \in nfs : h.obj \in Subvols /\ Live(h.obj) =>
                      Accepts(h) /\ Resolve(h.id) = h.obj

\* ... and one of an object that is gone is not served.
GoneIsStale ==
    Up => \A h \in nfs :
            ~Live(h.obj) => ~Accepts(h) \/ Resolve(h.id) \in NotServed

\* (3) A row whose object is gone (its inode number maybe recycled)
\* resolves to ESTALE (EIO during an outage) at every entry point: a reopen
\* by handle (OpenNode, and through it ParentOf and the start's probe) and
\* a probe of a name (UpsertInode, which must not take it over for another
\* object).
ReuseDetected ==
    Up => \A r \in Ids :
            rows[r].ex /\ ~Live(rows[r].obj) =>
              /\ Resolve(r) \in NotServed
              /\ \A o \in Files :
                   bState[o] = "alive" => ~UpsertMatch(rows[r], IdentOf(o))

\* (4) dcfs never replies with a generation other than that of the inode
\* the kernel holds for the nodeid (fuse_iget would mark it bad: EIO).
NoBadInode == ~badMade

\* (5) The birth time (row F332; the note's section 3.3). A live object's
\* file row matches the object's probe (FindMatchingRows). Only where a
\* live object's row cannot rightly stop matching: no ProbeByName,
\* VolatileHandles or Swap.
LiveRowMatches ==
    \A r \in FileRowIds(rows) :
      bState[rows[r].obj] = "alive"
        => UpsertMatch(rows[r], IdentOf(rows[r].obj))

\* ... the listing's compare (RecordChild) is BtAgree ...
CompareAgrees == ~cmpSplit

\* ... within a run, a file row that keeps its object keeps a known birth
\* time (PowerLoss, which rolls rows back, is not within a run) ...
KnownBtimeKept ==
    [][(Up /\ Up') =>
         \A r \in Ids :
           rows[r].ex /\ rows'[r].ex
           /\ rows'[r].obj = rows[r].obj /\ KnownBt(rows[r].bt)
             => rows'[r].bt = rows[r].bt]_vars

\* ... the root row's is unknown or the root's it was written from ...
RootBtimeIsTheRoots == dbRootBt \in {0, dbRootOf}

\* ... a root row written from the same root keeps a known birth time
\* (listed only where SwapRootBt = "other": a refused start then meets
\* another root) ...
KnownRootBtimeKept ==
    [][(KnownBt(dbRootBt) /\ dbRootOf' = dbRootOf) => dbRootBt' = dbRootBt]_vars

\* ... and the recorder's "bt" outcome of a resolve (IdentityResolved, Key)
\* is the one dcfs decides.
RecordedOutcomeAgrees ==
    \A r \in FileRowIds(rows), x \in Objs :
      BtOutcome(TracedKnown(rows[r].bt), TracedKnown(Btime(x)),
                rows[r].bt, Btime(x))
        = BtOutcome(KnownBt(rows[r].bt), KnownBt(Btime(x)),
                    rows[r].bt, Btime(x))

\* (6) The clone (row F1346): dcfs never serves another filesystem
\* mounted below the backing, whether mounted before its start or after.
NoMountServed == ~mntServed

\* (7) Files, subvolumes and placeholders (row F1416): every nodeid the
\* kernel or the client holds for a subvolume is from SubBase up to below
\* PlaceBase, every one for a placeholder PlaceBase or above, and every one
\* for a file below SubBase, so no nodeid stands for two kinds. It rests
\* on row ids and inode numbers below 2^63 (the ASSUME on Ids) and on the
\* refusal of a tree id from PlaceBase - SubBase up (Servable).
NodeidKindsDisjoint ==
    \A h \in Refs :
      /\ (h.obj \in Subvols \cup Placeholders) = (h.id >= SubBase)
      /\ (h.obj \in Placeholders) = (h.id >= PlaceBase)

\* (8) SOURCE's own mount cannot be unmounted while dcfs serves (russ,
\* 2026-12-10: "Keep it. Hold a descriptor on the original mount."): an
\* umount of it fails with EBUSY, as README.md's unmount order relies on.
\* SourceUmount knows only the kernel's rule (srcHeld, mounts below), so
\* this fails on any path to Up that does not take the hold.
SourceBusyWhileServing == Up => srcMounted

\* (9) The decode of a handle (the plan's slice S5b): dcfs never answers
\* LOOKUP(nodeid, ".") with a subvolume outside SOURCE, nor with one nested
\* in a subvolume below it, which it shows as a stub and refuses inside
\* (and whose ".." is inside that stub), nor with the one SOURCE is in
\* (SOURCE itself is the root, nodeid 1): the kernel holds no inode of one.
OnlySourceDecoded ==
    \A r \in AllIds : kin[r].held => ~Elsewhere(kin[r].obj)

\* (10) The host's mounts below SOURCE stay where the host put them: no
\* request of dcfs's removes or moves a name the host has a mount on.
HostMountsKept == ~hostMntMoved

\* (11) One live object, one nodeid (row F1632): no two nodeids the kernel
\* holds stand for one object that still exists. Two would be two kernel
\* inodes for one backing file, whose cached attributes and pages, and
\* dcfs's own per-nodeid state, would diverge.
OneObjectOneNodeid ==
    \A r1, r2 \in Ids :
      r1 # r2 /\ kin[r1].held /\ kin[r2].held /\ Live(kin[r1].obj)
        => kin[r1].obj # kin[r2].obj

=============================================================================
