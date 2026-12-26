\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------------- MODULE kcache --------------------------------
(***************************************************************************)
(* The kernel's caches between a client and dcfs (plan step 12.20a; russ, *)
(* 2026-10-17: "this kind of subtle cache invalidation interaction with  *)
(* the kernel needs to be part of the formal model"). README.md ("The     *)
(* kernel cache model") explains it; this comment says what is in it.     *)
(*                                                                         *)
(* The kernel serves a client from its dentries (positive and negative)   *)
(* and its inodes' attributes without asking dcfs. A stat asks only when *)
(* a field it wants is marked stale (`inval_mask`) or the attribute       *)
(* timeout has ended (fs/fuse/dir.c:fuse_update_get_attr), so staleness   *)
(* is per field. The property (KernelServesCurrent): every field the      *)
(* kernel would serve with no request, and every unexpired dentry, is     *)
(* the backing's now. dcfs.tla shows that what dcfs's cache answers is    *)
(* what the backing holds (CacheNeverWrong, ReplyObservable); here that is *)
(* the starting assumption, standing in for 12.16's ideal filesystem      *)
(* (12.16a has only the reading pin). dcfs's own attribute records are in *)
(* the state for the place it failed (26.40b): DcfsRecordsCurrent.        *)
(*                                                                         *)
(* `Gaps` turns on client behaviours that need a drop of the kernel's     *)
(* attributes from dcfs; `Fixes` turns on the drops dcfs makes for them   *)
(* (built in kcache-drops: DirCacheFS::DropKernelAttrs) and 26.40b's      *)
(* record kept unknown, with a zero timeout, until the last FORGET. The   *)
(* real configurations have every gap and every fix: the code as it is.  *)
(* Each known_bugs/ variant named for a gap leaves its fix out: the code  *)
(* before kcache-drops, or before 26.40b.                                 *)
(*                                                                         *)
(* Timeouts: with `Expires` anything cached may expire at any step;      *)
(* without it nothing does (an effectively infinite timeout, 26.40c).    *)
(*                                                                         *)
(* Abstractions:                                                           *)
(*  - One directory D (an inode the kernel always holds) whose names are  *)
(*    `Names`; objects never reused (ident.tla's; the handle-open test,   *)
(*    test/qemu/guest/handle_open_test.cc, checks the kernel's side); no  *)
(*    hard links but the second name a relink retried after EEXIST gives  *)
(*    (Relink's RetriedName). The link count is the kernel's own          *)
(*    (drop_nlink).                                                       *)
(*  - Attribute fields in three groups, by how the kernel marks them      *)
(*    stale: "A" the access time (fuse_invalidate_atime), "T" the modify  *)
(*    group (mtime, ctime, size, blocks: FUSE_STATX_MODSIZE; a ctime-only *)
(*    mark, fuse_update_ctime, comes only with changes of the ctime       *)
(*    alone), "P" the mode and owners. Each holds a version; "A" never    *)
(*    changes value here, it is only marked stale.                        *)
(*  - A request is one step, but with "getattr_race" a GETATTR is two:   *)
(*    dcfs's reply, then the kernel's install of it, which it skips if   *)
(*    the inode's attr_version moved since it sent the request            *)
(*    (fs/fuse/inode.c:fuse_change_attributes). One GETATTR in flight.    *)
(*    LOOKUP's attributes are installed in the same step (the same race   *)
(*    exists there; the same fixes cover it).                             *)
(*  - dcfs sees no mmap, store or munmap of a passthrough file: a mapping *)
(*    holds the backing file (backing_file_mmap's vma_set_file), which    *)
(*    holds the FUSE dentry (backing_file_open's path_get of user_path), *)
(*    and its last munmap sends nothing. The last FORGET is the first    *)
(*    event after which no store through it can come.                     *)
(*  - A FUSE inode goes when its last reference does (inode_just_drop):   *)
(*    its dentry, a writable open, a mapping, a GETATTR in flight. Its    *)
(*    FORGET reaches dcfs in the same step (it can come later:            *)
(*    handle_open_test's wait; that delays only ReconcileWritten).        *)
(*  - One writable passthrough open per object; one mapping.             *)
(*  - Not modelled: readdir, readdirplus (but as a populate that gives a  *)
(*    removed object's row back, ResolveReinstates), the lockless         *)
(*    revalidation of an                                                  *)
(*    entry racing a rename, xattr values and ACLs, RENAME_WHITEOUT,     *)
(*    out-of-band changes.                                                *)
(*                                                                         *)
(* Kernel facts (Linux v7.3-rc7 and v6.12, fs/fuse unless named): dir.c   *)
(* fuse_dentry_revalidate, fuse_lookup, create_new_entry and               *)
(* fuse_atomic_open (a negative dentry dropped only on EEXIST, and no     *)
(* fuse_dir_changed on an error), fuse_unlink, fuse_entry_unlinked (bumps *)
(* attr_version), fuse_rename_common, fuse_dir_changed and                *)
(* fuse_update_ctime (no bump), fuse_update_get_attr, fuse_do_setattr     *)
(* (nothing on an error but EINTR); inode.c fuse_change_attributes,       *)
(* fuse_change_attributes_common (clears inval_mask, sets i_time, bumps), *)
(* fuse_reverse_inval_inode (bumps, marks every basic field); xattr.c     *)
(* fuse_setxattr; ioctl.c fuse_fileattr_set (nothing); file.c fuse_open   *)
(* (nothing), fuse_write_update_attr (bumps, MODSIZE); passthrough.c      *)
(* fuse_passthrough_mmap (fuse_file_accessed: the access time alone);     *)
(* fs/backing-file.c backing_file_mmap.                                   *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS
    Names,        \* D's names
    Objs,         \* object identities
    MaxChanges,   \* bound on changes of the backing
    Expires,      \* TRUE: anything cached may expire (finite timeouts)
    Gaps,         \* the client behaviours needing a drop that the
                  \* configuration lets happen (GapKinds)
    Fixes,        \* the drops the configuration's dcfs makes (FixKinds)
    BugNoSetflagsDrop,    \* FS_IOC_SETFLAGS replies without dropping the
                          \* kernel's attributes (before a104c9078)
    BugWriterAttrTimeout, \* a file open for writing is answered with the
                          \* configured attribute timeout, not zero
                          \* (before audit-races F1b: AttrTimeoutFor)
    BugDropBeforeChange,  \* "drop_at_open"'s drop sent before the open's
                          \* change of dcfs's state, with replies answered
                          \* between (only a dcfs serving more than one
                          \* request at a time could: FixKinds)
    Relinks,      \* TRUE: O_TMPFILE files, the client's O_PATH descriptors
                  \* of them, and the LINK that names one (also once it is a
                  \* removed object): "Removed objects and the relink" below
    Unknown       \* a model value: dcfs's record unknown

GapKinds == {"map_store",              \* stores through a live mapping
             "map_store_after_close",  \* and through one that outlived
                                       \* its open (26.40b)
             "getattr_race",           \* a GETATTR in flight across a
                                       \* change
             "create_error",           \* a create that fails after the
                                       \* backing made the object (3a)
             "create_eexist",          \* CreatedButNotCompleted's EEXIST
             "setattr_error",          \* a setattr that fails with the
                                       \* object changed
             "unread_lookup"}          \* a LOOKUP of a directory whose
                                       \* attributes dcfs does not know
                                       \* and cannot read (F3103)
\* Each fix's notify_inval_inode comes after the change it covers (the
\* backing call, dcfs's record and writer state: BeginWriting, phase 3)
\* and before the reply. A drop before the change would let a GETATTR sent
\* after it, answered before the change, install the old fields with the
\* full timeout (known_bugs/kcache_drop_before_change). Today dcfs serves
\* one request at a time, so no GETATTR is answered between a handler's
\* steps; the order is still required of the code, for when serving is
\* not single-threaded (row F1552). Only drop_at_open's order is checked
\* (DropEarly). drop_after_change's and error_paths' drops are made in the
\* step of the change they cover, so their order is assumed: one placed
\* before the backing change would reopen getattr_race once serving is
\* concurrent, and the model cannot show it.
FixKinds == {"drop_at_open",       \* notify_inval_inode at a writable
                                   \* open, after BeginWriting
             "drop_after_change",  \* notify_inval_inode of every inode a
                                   \* change made through dcfs touched,
                                   \* after its phase 3
             "error_paths",        \* after a backing change, an error
                                   \* reply drops what it changed: EEXIST
                                   \* for a create, notify_inval_inode
             "unknown_until_forget", \* 26.40b: no drop. A file with a
                                   \* writable open in this run keeps its
                                   \* record unknown, and every reply of
                                   \* its attributes a zero timeout, until
                                   \* the kernel's last FORGET of it
                                   \* (written_; MayStoreUnseen): what a
                                   \* mapping that outlived its open
                                   \* stores, the next stat reads
             "unread_zero_timeout"} \* the entry an "unread_lookup" gets
                                   \* carries the row's last known
                                   \* attributes with a zero timeout

ASSUME /\ Gaps \subseteq GapKinds /\ Fixes \subseteq FixKinds

D == "D"            \* the directory's inode
NoObj == "none"     \* a name that holds nothing
Neg == "neg"        \* a negative dentry
NoDentry == "nodentry"
NoMap == "nomap"
Live == "live"
Outlived == "outlived"

Inodes == Objs \cup {D}
Fields == {"T", "P"}          \* the fields with values
AllMarks == {"A", "T", "P"}   \* every basic field, as a stale mark
Fresh == [f \in Fields |-> 0]

ASSUME /\ Names # {} /\ Objs # {}
       /\ {D, NoObj, Neg, NoDentry} \cap Objs = {}

Gap(g) == g \in Gaps
Fix(x) == x \in Fixes
\* A fix's drop made with the change it covers, in its place.
Placed(x) == Fix(x) /\ ~(x = "drop_at_open" /\ BugDropBeforeChange)
EarlyOpen == BugDropBeforeChange /\ Fix("drop_at_open")

VARIABLES
    bN,      \* bN[n]: the object D's name n holds on the backing, or NoObj
    b,       \* b[i]: inode i's fields on the backing
    used,    \* the objects made so far
    dA,      \* dA[o]: dcfs's record of o's fields, or Unknown
    written, \* written[o]: o had a writable open in this run, the kernel
             \* has not forgotten it since and dcfs has not removed its last
             \* link (DirCacheFS::written_)
    kE,      \* kE[n]: the kernel's dentry of n: an object, Neg or NoDentry
    kEV,     \* kEV[n]: the dentry's timeout has not ended
    kv,      \* kv[i]: the kernel's cached fields of inode i
    kinv,    \* kinv[i]: its fields marked stale (fuse_inode's inval_mask)
    kt,      \* kt[i]: its attribute timeout has not ended (i_time)
    fly,     \* the GETATTR between dcfs's reply and the kernel's install,
             \* a set of at most one [i, v, z (zero timeout), stale
             \* (attr_version moved since it was sent)]
    wOpen,   \* wOpen[o]: the client holds o open for writing (passthrough)
    mapped,  \* mapped[o]: its writable MAP_SHARED mapping: NoMap, Live (its
             \* open is still open) or Outlived
    changes, \* changes of the backing so far (the bound)
    early,   \* with BugDropBeforeChange: the files whose open's drop was
             \* made and whose open has not changed dcfs's state yet
    pin,     \* pin[o]: the client holds o by an O_PATH descriptor (no
             \* FUSE open: the kernel holds the inode, dcfs sees nothing)
    lnk,     \* lnk[o]: o is an O_TMPFILE file no link has named yet: the
             \* kernel's I_LINKABLE, the only state in which a LINK of an
             \* object with no name left can succeed
    rl       \* rl[o]: "unrec" while a removed record answers for o though a
             \* LINK named it (its record failed: Removed::named, no
             \* row); and, a ghost for the reach witnesses, "linked" once a
             \* relink recorded it, "reinstated" once a later resolve gave
             \* the row back, "settled" once the last FORGET did; "none"
             \* otherwise

vars == <<bN, b, used, dA, written, kE, kEV, kv, kinv, kt, fly, wOpen,
          mapped, changes, early, pin, lnk, rl>>

Versions == 0..MaxChanges
Values == [Fields -> Versions]

TypeOK ==
    /\ bN \in [Names -> Objs \cup {NoObj}]
    /\ b \in [Inodes -> Values]
    /\ used \subseteq Objs
    /\ DOMAIN dA = Objs /\ \A o \in Objs : dA[o] = Unknown \/ dA[o] \in Values
    /\ written \in [Objs -> BOOLEAN]
    /\ kE \in [Names -> Objs \cup {Neg, NoDentry}]
    /\ kEV \in [Names -> BOOLEAN]
    /\ kv \in [Inodes -> Values]
    /\ kinv \in [Inodes -> SUBSET AllMarks]
    /\ kt \in [Inodes -> BOOLEAN]
    /\ Cardinality(fly) <= 1
    /\ fly \subseteq [i : Inodes, v : Values, z : BOOLEAN, stale : BOOLEAN]
    /\ wOpen \in [Objs -> BOOLEAN]
    /\ mapped \in [Objs -> {NoMap, Live, Outlived}]
    /\ changes \in 0..MaxChanges
    /\ early \subseteq Objs
    /\ pin \in [Objs -> BOOLEAN]
    /\ lnk \in [Objs -> BOOLEAN]
    /\ rl \in [Objs -> {"none", "unrec", "linked", "reinstated", "settled"}]

Init ==
    /\ bN = [n \in Names |-> NoObj]
    /\ b = [i \in Inodes |-> Fresh]
    /\ used = {}
    /\ dA = [o \in Objs |-> Unknown]
    /\ written = [o \in Objs |-> FALSE]
    /\ kE = [n \in Names |-> NoDentry]
    /\ kEV = [n \in Names |-> FALSE]
    /\ kv = [i \in Inodes |-> Fresh]
    /\ kinv = [i \in Inodes |-> AllMarks]
    /\ kt = [i \in Inodes |-> FALSE]
    /\ fly = {}
    /\ wOpen = [o \in Objs |-> FALSE]
    /\ mapped = [o \in Objs |-> NoMap]
    /\ changes = 0
    /\ early = {}
    /\ pin = [o \in Objs |-> FALSE]
    /\ lnk = [o \in Objs |-> FALSE]
    /\ rl = [o \in Objs |-> "none"]

-----------------------------------------------------------------------------
(* What each side holds.                                                   *)

BEntry(n) == IF bN[n] = NoObj THEN Neg ELSE bN[n]
Named(o) == \E n \in Names : bN[n] = o
KValid(n) == kE[n] # NoDentry /\ kEV[n]

\* What holds inode i in the kernel, given the next state's dentries, opens,
\* mappings, GETATTR in flight and O_PATH descriptors. D always.
Held(i, e, w, m, fl, pn) ==
    IF i = D THEN TRUE
    ELSE \/ \E n \in Names : e[n] = i
         \/ w[i] \/ m[i] # NoMap \/ pn[i]
         \/ \E r \in fl : r.i = i

\* The fields dcfs replies for inode i (DirCacheFS::Getattr, EntryFor):
\* D's and an unrecorded object's from a statx, a recorded one's from its
\* record (for a removed object, from the descriptor held across the
\* removal: RequireAttrOrRemoved).
Reply(i) == IF i # D /\ Named(i) /\ dA[i] # Unknown THEN dA[i] ELSE b[i]

\* With "unknown_until_forget": the kernel may store to o with no request,
\* through a mapping that outlived o's writable open, until its last
\* FORGET (DirCacheFS::MayStoreUnseen: open_for_write_ or written_).
Unseen(o) == wOpen[o] \/ (Fix("unknown_until_forget") /\ written[o])

\* dcfs's record of o after it answers for o: filled if unknown
\* (FillAttrs), never while o is open for writing (dcfs.tla's
\* WritableOpenUnknown) or, with "unknown_until_forget", may be stored to
\* unseen (WriteAttrs).
\* (An object a removed record answers for, its name given by a relink
\* whose record failed, has no row to fill: a GETATTR answers from the
\* record; a resolve of the name gives the row back, LookupReinstates.)
Filled(o) ==
    IF Unseen(o) THEN Unknown
    ELSE IF rl[o] = "unrec" THEN dA[o]
    ELSE IF dA[o] = Unknown /\ Named(o) THEN b[o]
    ELSE dA[o]

FillOf(i) == IF i = D THEN dA ELSE [dA EXCEPT ![i] = Filled(i)]

\* dcfs's reply carries a zero attribute timeout for a file open for writing
\* and, with "unknown_until_forget", for one that may be stored to unseen
\* and for a removed one (DirCacheFS::AttrTimeoutFor). A removed object
\* has left written_ (RetireRemoved) but may still have a mapping: dcfs
\* answers it from a statx of its held descriptor (RequireAttrOrRemoved),
\* current, and the zero timeout keeps the kernel asking.
Zero(i) ==
    /\ i # D /\ ~BugWriterAttrTimeout
    /\ \/ Unseen(i)
       \/ Fix("unknown_until_forget") /\ (~Named(i) \/ rl[i] = "unrec")

\* dcfs's record after a change of o through dcfs (phase 3's read back,
\* unknown while open for writing or stored to unseen).
\* (One a removed record answers for has no row: SetattrRemoved and its
\* kin record nothing.)
Recorded(o, v) == IF Unseen(o) \/ rl[o] = "unrec" THEN Unknown ELSE v

-----------------------------------------------------------------------------
(* The kernel's attribute caches, as functions of the next state: `K` is a *)
(* record [v, inv, t, fly] that each step transforms.                      *)

KNow == [v |-> kv, inv |-> kinv, t |-> kt, fly |-> fly]

\* attr_version of i moves (fuse_change_attributes_common,
\* fuse_entry_unlinked, fuse_write_update_attr, fuse_reverse_inval_inode):
\* a GETATTR of i in flight will not be installed.
KBump(K, i) ==
    [K EXCEPT !.fly = {IF r.i = i THEN [r EXCEPT !.stale = TRUE] ELSE r :
                       r \in @}]

\* fields `S` of i marked stale, attr_version left alone (fuse_dir_changed,
\* fuse_update_ctime, fuse_invalidate_atime).
KMark(K, i, S) == [K EXCEPT !.inv[i] = @ \cup S]

\* A reply's fields installed (fuse_change_attributes_common): marks
\* cleared, the timeout set (expired at once for a zero one), a bump.
KInstall(K, i, v, z) ==
    KBump([K EXCEPT !.v[i] = v, !.inv[i] = {}, !.t[i] = ~z], i)

\* dcfs's notify_inval_inode of i, attributes only
\* (fuse_reverse_inval_inode): every field stale, and a bump.
KDrop(K, i) == KBump(KMark(K, i, AllMarks), i)

\* KDrop of each of `I` where `cond`.
KDropAllIf(K, I, cond) ==
    IF ~cond THEN K
    ELSE [K EXCEPT !.inv = [i \in Inodes |-> IF i \in I THEN AllMarks
                                              ELSE @[i]],
                   !.fly = {IF r.i \in I THEN [r EXCEPT !.stale = TRUE]
                            ELSE r : r \in @}]

-----------------------------------------------------------------------------
(* Every step ends here: the kernel lets go of each inode nothing holds   *)
(* any more (its attributes go with it), and dcfs, at its FORGET,         *)
(* reconciles a written file's record (DirCacheFS::Forget,                *)
(* ReconcileWritten).                                                     *)
\* (The relink's steps also give the next state's O_PATH descriptors, `pn`,
\* I_LINKABLE marks, `lk`, and `rf` (rl): StepR. The last FORGET of an
\* object a removed record answers for though it has a name gives it its
\* row back, current (RecordNamedRemoved): nothing can store to it after.)
StepR(bn, bb, us, da, wr, e, ev, K, w, m, ch, ea, pn, lk, rf) ==
    LET gone == {o \in Objs : Held(o, kE, wOpen, mapped, fly, pin)
                              /\ ~Held(o, e, w, m, K.fly, pn)}
        named(o) == \E n \in Names : bn[n] = o
    IN /\ bN' = bn /\ b' = bb /\ used' = us
       /\ dA' = [o \in Objs |->
                   IF o \in gone /\ (wr[o] \/ (rf[o] = "unrec" /\ named(o)))
                   THEN bb[o] ELSE da[o]]
       /\ rl' = [o \in Objs |-> IF o \in gone /\ rf[o] = "unrec"
                                THEN "settled" ELSE rf[o]]
       /\ written' = [o \in Objs |-> IF o \in gone THEN FALSE ELSE wr[o]]
       /\ kE' = e /\ kEV' = ev
       /\ kv' = K.v
       /\ kinv' = [i \in Inodes |-> IF Held(i, e, w, m, K.fly, pn)
                                     THEN K.inv[i] ELSE AllMarks]
       /\ kt' = [i \in Inodes |-> Held(i, e, w, m, K.fly, pn) /\ K.t[i]]
       /\ fly' = K.fly
       /\ wOpen' = w /\ mapped' = m /\ changes' = ch /\ early' = ea
       \* (I_LINKABLE is the kernel inode's: it goes with the inode.)
       /\ pin' = pn /\ lnk' = [o \in Objs |-> lk[o] /\ o \notin gone]

StepE(bn, bb, us, da, wr, e, ev, K, w, m, ch, ea) ==
    StepR(bn, bb, us, da, wr, e, ev, K, w, m, ch, ea, pin, lnk, rl)

Step(bn, bb, us, da, wr, e, ev, K, w, m, ch) ==
    StepE(bn, bb, us, da, wr, e, ev, K, w, m, ch, early)

KernelStep(e, ev, K) ==
    Step(bN, b, used, dA, written, e, ev, K, wOpen, mapped, changes)

\* A step of the kernel's attribute caches alone.
CacheStep(K) == KernelStep(kE, kEV, K)

\* A change of the backing through dcfs: its fields, dcfs's records, the
\* kernel's caches after the reply.
Change(bn, bb, us, da, e, ev, K) ==
    Step(bn, bb, us, da, written, e, ev, K, wOpen, mapped, changes + 1)

\* A change that removes the last link of each of `R`: each leaves written_
\* (DirCacheFS::RetiredInMemory), at once, or at its last release if it is
\* open (Release's RetireRemoved); either way open_for_write_ covers it
\* until then.
ChangeRemoving(bn, bb, us, da, e, ev, K, R) ==
    Step(bn, bb, us, da, [o \in Objs |-> IF o \in R THEN FALSE ELSE written[o]],
         e, ev, K, wOpen, mapped, changes + 1)

CanChange == changes < MaxChanges

-----------------------------------------------------------------------------
(* Requests the client's kernel sends, and what it does with the replies. *)

\* A stat that needs dcfs: some field is stale or the timeout has ended.
NeedsAsk(i) == kinv[i] # {} \/ ~kt[i]

\* LOOKUP of n, when the kernel has no unexpired dentry of it: the entry
\* and, for a positive one, its attributes installed; dcfs fills its record.
Lookup(n) ==
    /\ ~KValid(n)
    /\ BEntry(n) \in Objs => rl[BEntry(n)] # "unrec"
    /\ LET r == BEntry(n)
       IN Step(bN, b, used, IF r \in Objs THEN FillOf(r) ELSE dA, written,
               [kE EXCEPT ![n] = r], [kEV EXCEPT ![n] = TRUE],
               IF r \in Objs THEN KInstall(KNow, r, Reply(r), Zero(r))
               ELSE KNow,
               wOpen, mapped, changes)

\* "unread_lookup": the kernel asks for a name it may still hold (a mkdir
\* or an exclusive create of it, a rename onto it, the retry after ESTALE:
\* fs/namei.c's LOOKUP_EXCL, LOOKUP_RENAME_TARGET, LOOKUP_REVAL), and dcfs
\* knows the name and its object but not the object's attributes, and cannot
\* read them. An error would have the kernel drop the name and detach what is
\* mounted on it (d_invalidate), so dcfs answers the entry from the row
\* (DirCacheFS::EntryOfKnownDirectory): attributes of any time before. Only
\* for a directory, which no open for writing or mapping ever has.
LookupUnread(n) ==
    /\ Gap("unread_lookup") /\ bN[n] \in Objs
    /\ LET o == bN[n]
       IN /\ dA[o] = Unknown /\ rl[o] = "none"
          /\ ~wOpen[o] /\ ~written[o] /\ mapped[o] = NoMap
          /\ \E v \in {w \in Values : \A f \in Fields : w[f] <= b[o][f]} :
               KernelStep([kE EXCEPT ![n] = o], [kEV EXCEPT ![n] = TRUE],
                          KInstall(KNow, o, v, Fix("unread_zero_timeout")))

\* GETATTR of an inode whose stat needs dcfs, in one step.
Getattr(i) ==
    /\ ~Gap("getattr_race")
    /\ Held(i, kE, wOpen, mapped, fly, pin) /\ NeedsAsk(i)
    /\ Step(bN, b, used, FillOf(i), written, kE, kEV,
            KInstall(KNow, i, Reply(i), Zero(i)), wOpen, mapped, changes)

\* With "getattr_race": dcfs's reply, read now ...
GetattrSend(i) ==
    /\ Gap("getattr_race") /\ fly = {}
    /\ Held(i, kE, wOpen, mapped, fly, pin) /\ NeedsAsk(i)
    /\ Step(bN, b, used, FillOf(i), written, kE, kEV,
            [KNow EXCEPT !.fly = {[i |-> i, v |-> Reply(i), z |-> Zero(i),
                                   stale |-> FALSE]}],
            wOpen, mapped, changes)

\* ... and the kernel's install of it, later, unless attr_version moved.
GetattrInstall ==
    \E r \in fly :
       LET K == [KNow EXCEPT !.fly = {}]
       IN CacheStep(IF r.stale THEN K ELSE KInstall(K, r.i, r.v, r.z))

ExpireEntry(n) ==
    /\ Expires /\ KValid(n)
    /\ KernelStep(kE, [kEV EXCEPT ![n] = FALSE], KNow)

ExpireAttrs(i) ==
    /\ Expires /\ kt[i]
    /\ CacheStep([KNow EXCEPT !.t[i] = FALSE])

\* The kernel drops n's dentry (memory pressure, drop_caches); not one in
\* use by an open file or a mapping.
Evict(n) ==
    /\ kE[n] # NoDentry
    /\ kE[n] \in Objs => ~wOpen[kE[n]] /\ mapped[kE[n]] = NoMap
    /\ KernelStep([kE EXCEPT ![n] = NoDentry], [kEV EXCEPT ![n] = FALSE],
                  KNow)

Walked(n, o) == KValid(n) /\ kE[n] = o /\ bN[n] = o

\* With "drop_after_change": dcfs drops the kernel's attributes of every
\* inode `I` the change touched, before it replies.
AfterChange(K, I) == KDropAllIf(K, I, Placed("drop_after_change"))

\* MKNOD or CREATE of n, looked up as negative: the kernel instantiates the
\* reply and marks D's modify fields stale (create_new_entry,
\* fuse_dir_changed: FUSE_STATX_MODDIR).
Create(n, o) ==
    /\ CanChange
    /\ KValid(n) /\ kE[n] = Neg /\ bN[n] = NoObj /\ o \notin used
    /\ Change([bN EXCEPT ![n] = o], [b EXCEPT ![D].T = @ + 1],
              used \cup {o}, [dA EXCEPT ![o] = Fresh],
              [kE EXCEPT ![n] = o], [kEV EXCEPT ![n] = TRUE],
              AfterChange(KMark(KInstall(KNow, o, Fresh, FALSE), D, {"T"}),
                          {D}))

\* A create whose backing syscall made o but whose reply is an error:
\* "create_error" any error but EEXIST (RecordNewChild's open of the new
\* object failing), "create_eexist" CreatedButNotCompleted's EEXIST. The
\* kernel drops its negative dentry on EEXIST only, and marks nothing of
\* D's on an error. With "error_paths" dcfs replies EEXIST and drops D's
\* attributes. A backing that fails the create itself with o made is
\* "create_error" too: dcfs then replies ESTALE, and gives the error to the
\* LOOKUP that the kernel repeats the call with, which drops the dentry as
\* well (DirCacheFS::AskedAgain; one step here). Not modelled: the callers
\* that repeat nothing (nfsd, a socket's bind), for which it stays (F3207).
CreateFails(n, o) ==
    /\ CanChange
    /\ KValid(n) /\ kE[n] = Neg /\ bN[n] = NoObj /\ o \notin used
    /\ \E eexist \in BOOLEAN :
         /\ IF eexist THEN Gap("create_eexist") ELSE Gap("create_error")
         /\ LET fixed == Fix("error_paths")
                drops == eexist \/ fixed
            IN Change([bN EXCEPT ![n] = o], [b EXCEPT ![D].T = @ + 1],
                      used \cup {o}, dA,
                      IF drops THEN [kE EXCEPT ![n] = NoDentry] ELSE kE,
                      IF drops THEN [kEV EXCEPT ![n] = FALSE] ELSE kEV,
                      KDropAllIf(KNow, {D}, Placed("error_paths")))

\* UNLINK of n: o's ctime and D's modify fields change. The kernel marks
\* D's stale, o's ctime stale with a bump (fuse_entry_unlinked), and leaves
\* an expired negative dentry.
\* (Its resolve first: an object a removed record answers for has its row
\* given back there, ResolveReinstates. Its last link only if it has no
\* other name: a relink retried after EEXIST can give it two.)
OtherName(o, n) == \E x \in Names \ {n} : bN[x] = o
\* Whether a removal of o's name n leaves o in written_: while o has
\* another name (RemoveChild retires only an object with no link left).
\* known_bugs/kcache_relink_unlink_drops_written overrides it.
KeepsWrittenCode(o, n) == OtherName(o, n)
KeepsWritten(o, n) == KeepsWrittenCode(o, n)
Unlink(n, o) ==
    /\ CanChange
    /\ Walked(n, o) /\ rl[o] # "unrec"
    /\ ChangeRemoving([bN EXCEPT ![n] = NoObj],
              [b EXCEPT ![o].T = @ + 1, ![D].T = @ + 1], used,
              [dA EXCEPT ![o] = Unknown],
              [kE EXCEPT ![n] = Neg], [kEV EXCEPT ![n] = FALSE],
              AfterChange(KMark(KBump(KMark(KNow, o, {"T"}), o), D, {"T"}),
                          {D, o}), IF KeepsWritten(o, n) THEN {} ELSE {o})

\* RENAME of n to m: the moved object's ctime, a replaced one's, D's
\* modify fields. The kernel marks the moved one's ctime stale (no bump),
\* the replaced one's with a bump, D's (fuse_rename_common), and moves the
\* dentry.
Rename(n, m, o) ==
    /\ CanChange
    /\ n # m /\ Walked(n, o) /\ KValid(m) /\ kE[m] = BEntry(m)
    /\ rl[o] # "unrec" /\ (bN[m] \in Objs => rl[bN[m]] # "unrec")
    \* (Two names of one object: the kernel's rename does nothing and
    \* sends nothing, fs/namei.c:vfs_rename's source == target.)
    /\ bN[m] # o
    /\ LET old == bN[m]
           touched == IF old = NoObj THEN {o} ELSE {o, old}
           K1 == KMark(KMark(KNow, o, {"T"}), D, {"T"})
           K2 == IF old = NoObj THEN K1 ELSE KBump(KMark(K1, old, {"T"}), old)
       IN ChangeRemoving([bN EXCEPT ![m] = o, ![n] = NoObj],
                 [i \in Inodes |-> IF i \in touched \cup {D}
                                   THEN [b[i] EXCEPT !.T = @ + 1] ELSE b[i]],
                 used,
                 [x \in Objs |-> IF x \in touched THEN Unknown ELSE dA[x]],
                 [kE EXCEPT ![m] = o, ![n] = NoDentry],
                 [kEV EXCEPT ![m] = kEV[n], ![n] = FALSE],
                 AfterChange(K2, touched \cup {D}),
                 IF old = NoObj \/ KeepsWritten(old, m) THEN {} ELSE {old})

\* RENAME_EXCHANGE: both ctimes and D's; the kernel marks both and D's
\* (no bump) and swaps the dentries.
Exchange(n, m, o, p) ==
    /\ CanChange
    /\ n # m /\ Walked(n, o) /\ Walked(m, p)
    /\ rl[o] # "unrec" /\ rl[p] # "unrec" /\ o # p
    /\ Change([bN EXCEPT ![m] = o, ![n] = p],
              [b EXCEPT ![o].T = @ + 1, ![p].T = @ + 1, ![D].T = @ + 1],
              used, [dA EXCEPT ![o] = Unknown, ![p] = Unknown],
              [kE EXCEPT ![m] = o, ![n] = p],
              [kEV EXCEPT ![m] = kEV[n], ![n] = kEV[m]],
              AfterChange(KMark(KMark(KMark(KNow, o, {"T"}), p, {"T"}),
                                D, {"T"}), {o, p, D}))

\* The fields of o after a change of `S` (the ctime always changes).
Changed(o, S) == [f \in Fields |-> IF f \in S THEN b[o][f] + 1 ELSE b[o][f]]

HeldNow(o) == Held(o, kE, wOpen, mapped, fly, pin)

\* SETATTR changing `S`: the kernel installs the reply (fuse_do_setattr).
Setattr(o) ==
    /\ CanChange /\ HeldNow(o)
    /\ \E S \in {{"T"}, {"T", "P"}} :
         Change(bN, [b EXCEPT ![o] = Changed(o, S)], used,
                [dA EXCEPT ![o] = Recorded(o, Changed(o, S))], kE, kEV,
                KInstall(KNow, o, Changed(o, S), Zero(o)))

\* "setattr_error": a SETATTR that fails with the object changed, by an
\* earlier backing call (the size, backing.cc:SetAttr) or by the one that
\* failed (ext4's chmod on a full disk); dcfs replies the error and the
\* kernel keeps what it had. With "error_paths" dcfs drops it, on every
\* error: which case it is, the error does not say.
SetattrFails(o) ==
    /\ CanChange /\ HeldNow(o) /\ Gap("setattr_error")
    /\ Change(bN, [b EXCEPT ![o] = Changed(o, {"T"})], used,
              [dA EXCEPT ![o] = Unknown], kE, kEV,
              KDropAllIf(KNow, {o}, Placed("error_paths")))

\* SETXATTR or REMOVEXATTR: the ctime; the kernel marks it stale.
Setxattr(o) ==
    /\ CanChange /\ HeldNow(o)
    /\ Change(bN, [b EXCEPT ![o] = Changed(o, {"T"})], used,
              [dA EXCEPT ![o] = Recorded(o, Changed(o, {"T"}))], kE, kEV,
              AfterChange(KMark(KNow, o, {"T"}), {o}))

\* FS_IOC_SETFLAGS or FS_IOC_FSSETXATTR: the ctime, and on xfs maybe
\* setuid cleared; the kernel does nothing (fuse_fileattr_set), so dcfs
\* drops its attributes before it replies (DirCacheFS::Ioctl,
\* KernelCache::DropAttributes).
SetFlags(o) ==
    /\ CanChange /\ HeldNow(o)
    /\ \E S \in {{"T"}, {"T", "P"}} :
         Change(bN, [b EXCEPT ![o] = Changed(o, S)], used,
                [dA EXCEPT ![o] = Recorded(o, Changed(o, S))], kE, kEV,
                IF BugNoSetflagsDrop THEN KNow ELSE KDrop(KNow, o))

\* OPEN of o for writing: the kernel keeps its attributes (fuse_open);
\* dcfs makes its record unknown (BeginWriting). With "drop_at_open" dcfs
\* drops the kernel's attributes before it replies.
OpenW(n, o) ==
    /\ Walked(n, o) /\ ~wOpen[o]
    /\ EarlyOpen => o \in early
    /\ StepE(bN, b, used, [dA EXCEPT ![o] = Unknown],
             [written EXCEPT ![o] = TRUE], kE, kEV,
             KDropAllIf(KNow, {o}, Placed("drop_at_open")),
             [wOpen EXCEPT ![o] = TRUE], mapped, changes, early \ {o})

\* A passthrough write: the modify fields; the kernel marks them stale
\* with a bump (fuse_write_update_attr). Setuid and setgid are not the
\* write's: the kernel removes them first, as the caller, with a SETATTR
\* (backing_file_write_iter's file_remove_privs on the FUSE file, which
\* fuse_setattr sends for ATTR_FORCE; dcfs answers it,
\* DirCacheFS::Setattr), a Setattr step here; the backing write runs with
\* dcfs's credentials (fs/fuse/backing.c's fb->cred, CAP_FSETID) and
\* clears nothing.
Write(o) ==
    /\ CanChange /\ wOpen[o]
    /\ Change(bN, [b EXCEPT ![o] = Changed(o, {"T"})], used, dA, kE, kEV,
              KBump(KMark(KNow, o, {"T"}), o))

\* mmap(MAP_SHARED, PROT_WRITE): the kernel marks the access time alone
\* stale (fuse_file_accessed).
Mmap(o) ==
    /\ wOpen[o] /\ mapped[o] = NoMap
    /\ Step(bN, b, used, dA, written, kE, kEV, KMark(KNow, o, {"A"}),
            wOpen, [mapped EXCEPT ![o] = Live], changes)

\* A store through the mapping ("map_store"; through one that outlived its
\* open with "map_store_after_close"): the modify fields, no request.
MapStore(o) ==
    /\ CanChange /\ Gap("map_store")
    /\ mapped[o] = Live
       \/ (mapped[o] = Outlived /\ Gap("map_store_after_close"))
    /\ Change(bN, [b EXCEPT ![o] = Changed(o, {"T"})], used, dA, kE, kEV,
              KNow)

Munmap(o) ==
    /\ mapped[o] # NoMap
    /\ Step(bN, b, used, dA, written, kE, kEV, KNow, wOpen,
            [mapped EXCEPT ![o] = NoMap], changes)

\* The last RELEASE (at close(2), with a mapping too: the mapping holds the
\* backing file, not the FUSE one): without the fix dcfs records the
\* fields it reads as current; with "unknown_until_forget" it only reads
\* them for the last FORGET (EndWriting, ReadAttrsFromFd,
\* WrittenFiles::NoteReleased) and they stay unknown.
\* The relink's rule ("Removed objects and the relink", below): a relinked
\* object is a written file, always (RelinkWritten). No flag on the removed
\* record is needed (the section below says why).
RelinkWrittenCode(o) == TRUE
RelinkWritten(o) == RelinkWrittenCode(o)
\* Whether o is a removed object (DirCacheFS::removed_): an O_TMPFILE file
\* whose retirement took its written_ entry (ReleaseW). (Tmpfile puts
\* such a file in written_, and nothing but its retirement or its last
\* FORGET takes it out; OpenWRemoved puts none back.)
Removed(o) == lnk[o] /\ ~written[o]
\* Whether the relink's record keeps o's fields unknown (WriteAttrs, given
\* the written_ entry `wr` it leaves): while a store may come unseen.
\* known_bugs/kcache_relink_writer_untracked overrides it with the code on
\* main, whose RecordRelinked inserts the row of a removed object with
\* attrs_valid = 1 whatever is open (kSqlReinstateInode).
RelinkKeepsUnknownCode(o, wr) ==
    wOpen[o] \/ (Fix("unknown_until_forget") /\ wr)
RelinkKeepsUnknown(o, wr) == RelinkKeepsUnknownCode(o, wr)

\* The last RELEASE of an object with no name left retires it (Release's
\* delete_row, RetireRemoved, RetiredInMemory): written_ lets go of it (an
\* unlinked object left it at its unlink already, ChangeRemoving; only an
\* O_TMPFILE file closed unnamed has an entry here).
ReleaseW(o) ==
    /\ wOpen[o]
    /\ StepR(bN, b, used,
             [dA EXCEPT ![o] = IF Named(o) /\ ~Fix("unknown_until_forget")
                               THEN b[o] ELSE Unknown],
             IF Named(o) THEN written ELSE [written EXCEPT ![o] = FALSE],
             kE, kEV, KNow, [wOpen EXCEPT ![o] = FALSE],
             [mapped EXCEPT ![o] = IF @ = Live THEN Outlived ELSE @], changes,
             early, pin, lnk, rl)

-----------------------------------------------------------------------------
(* Removed objects and the relink (Relinks). A LINK of an inode with no    *)
(* name left succeeds only if it is I_LINKABLE: an O_TMPFILE file made     *)
(* without O_EXCL that no link has named yet (fs/namei.c:vfs_link refuses   *)
(* i_nlink 0 without it, ENOENT, and clears it on success; vfs_tmpfile     *)
(* sets it; Linux v7.3-rc7 and v6.12; test/qemu/guest/removed_test.cc     *)
(* pins both through dcfs against the backing: RemovedLink's ENOENT,       *)
(* TmpfileLink's link). The FUSE inode is the one checked,                 *)
(* so a file unlinked through dcfs is never linked again: only an          *)
(* O_TMPFILE file is, and O_TMPFILE always opens for writing               *)
(* (DirCacheFS::Tmpfile's BeginWriting). Closed unnamed while the client   *)
(* still holds it (here an O_PATH descriptor of it, `pin`; a mapping holds *)
(* it too), its last RELEASE retires it (ReleaseW) and a removed record    *)
(* answers for it (DirCacheFS::removed_, which has no row); the client may *)
(* open it for writing again through /proc/self/fd (OpenWRemoved) and link *)
(* it with linkat(AT_EMPTY_PATH) (Relink: DirCacheFS::LinkRemoved, whose   *)
(* RecordRelinked gives it its row back). A LINK of it while its O_TMPFILE *)
(* open is still open is DirCacheFS::Link's, its row and written_ entry    *)
(* there all along: the same step here.                                    *)
(*                                                                         *)
(* The rule (the Code operators): while a store through a mapping may      *)
(* come unseen, a named object's record stays unknown and its replies'     *)
(* timeout zero. Every relinkable object was born with a writable open     *)
(* (Tmpfile), so a relinked object is a written file, always: the relink   *)
(* puts it back in written_ (RelinkWritten), before its record, which     *)
(* WriteAttrs then keeps unknown (RelinkKeepsUnknown) until the last      *)
(* FORGET reconciles it. known_bugs/kcache_relink_writer_untracked is the  *)
(* code on main (no written_ entry after the relink, and the relinked     *)
(* row's attributes recorded current whatever is open);                    *)
(* known_bugs/kcache_relink_mapping_untracked is a half fix that tracks   *)
(* the relinked object only if a writer is open at the link.               *)

\* TMPFILE (DirCacheFS::Tmpfile): a new object with no name, open for
\* writing (BeginWriting: written_), its reply's attributes installed with
\* the zero timeout of an object with no name.
Tmpfile(o) ==
    /\ Relinks /\ CanChange /\ o \notin used
    /\ StepR(bN, b, used \cup {o}, [dA EXCEPT ![o] = Unknown],
             [written EXCEPT ![o] = TRUE], kE, kEV,
             KInstall(KNow, o, b[o], Zero(o)), [wOpen EXCEPT ![o] = TRUE],
             mapped, changes + 1, early, pin, [lnk EXCEPT ![o] = TRUE], rl)

\* The client opens /proc/self/fd/N of o's open file with O_PATH: no FUSE
\* request; the kernel holds o while the descriptor lives (Unpin closes it).
Pin(o) ==
    /\ Relinks /\ wOpen[o] /\ lnk[o] /\ ~pin[o]
    /\ StepR(bN, b, used, dA, written, kE, kEV, KNow, wOpen, mapped, changes,
             early, [pin EXCEPT ![o] = TRUE], lnk, rl)
Unpin(o) ==
    /\ pin[o]
    /\ StepR(bN, b, used, dA, written, kE, kEV, KNow, wOpen, mapped, changes,
             early, [pin EXCEPT ![o] = FALSE], lnk, rl)

\* OPEN for writing of the removed object, through /proc/self/fd of the
\* O_PATH descriptor: dcfs answers from the removed record (OpenInode,
\* RequireAttrOrRemoved), and BeginWriting puts it in open_for_write_ but
\* not in written_ (a removed object has no row; the relink's rule needs
\* nothing here). The drop at a writable open, as OpenW's.
OpenWRemoved(o) ==
    /\ Relinks /\ pin[o] /\ ~wOpen[o] /\ ~Named(o)
    /\ ~BugDropBeforeChange
    /\ StepR(bN, b, used, dA, written, kE, kEV,
             KDropAllIf(KNow, {o}, Placed("drop_at_open")),
             [wOpen EXCEPT ![o] = TRUE], mapped, changes, early, pin, lnk,
             rl)

\* LINK of o to n, looked up as negative, by linkat(AT_EMPTY_PATH) of the
\* O_PATH descriptor or of the open file (fs/fuse/dir.c:fuse_link): o's
\* ctime and link count, D's modify fields. dcfs gives o a row again
\* (RecordRelinked), in written_ if RelinkWritten, its record unknown
\* while a store may come unseen (WriteAttrs), and the removed record goes
\* (LinkRemoved's removed_.Erase); the reply carries a zero timeout under
\* the same condition (ReplyTimeoutFor). The kernel installs the reply's
\* attributes (create_new_nondir's fuse_iget), marks D's modify fields
\* stale (fuse_dir_changed) and sets o's ctime in its own cache
\* (fuse_update_ctime_in_cache, no stale mark: the reply's ctime here);
\* dcfs drops D's (DropKernelAttrs of newparent).
\* (Also of an object a failed relink named and its EEXIST left
\* I_LINKABLE: the kernel clears it only when the link succeeds,
\* fs/namei.c:vfs_link, so a retried LINK reaches LinkRemoved again, whose
\* linkat makes a second name: RetriedName.)
RetriedName(o) == rl[o] = "unrec"
Relink(n, o) ==
    /\ Relinks /\ CanChange
    /\ lnk[o] /\ (~Named(o) \/ RetriedName(o)) /\ (pin[o] \/ wOpen[o])
    /\ KValid(n) /\ kE[n] = Neg /\ bN[n] = NoObj
    /\ LET wr == RelinkWritten(o)
           bb == [b EXCEPT ![o] = Changed(o, {"T"}), ![D].T = @ + 1]
           unseen == wOpen[o] \/ (Fix("unknown_until_forget") /\ wr)
           z == unseen /\ ~BugWriterAttrTimeout
       IN StepR([bN EXCEPT ![n] = o], bb, used,
                [dA EXCEPT ![o] = IF RelinkKeepsUnknown(o, wr) THEN Unknown
                                  ELSE bb[o]],
                [written EXCEPT ![o] = wr],
                [kE EXCEPT ![n] = o], [kEV EXCEPT ![n] = TRUE],
                AfterChange(KMark(KInstall(KNow, o, bb[o], z), D, {"T"}),
                            {D}),
                wOpen, mapped, changes + 1, early, pin,
                [lnk EXCEPT ![o] = FALSE],
                [rl EXCEPT ![o] = IF Removed(o) THEN "linked" ELSE @])

\* The same LINK of a removed object whose record fails after the linkat
\* (RecordRelinked's error; DirCacheFS::LinkRemoved): the name holds o, the
\* removed record stays and notes it (Removed::named), no row (dA
\* unknown: the model's dA of an object with no name, which a setattr of
\* the removed object may have set, stands for no row), written_ as it
\* was. The reply is the row's last attributes with no timeout, or, for a
\* row with no times, EEXIST (LinkNotCompleted), which drops o's
\* attributes and makes the kernel drop its negative dentry of n; the name
\* stays on the backing though the reply is an error, and the kernel's
\* inode stays I_LINKABLE (an error leaves it: vfs_link), so the client
\* may LINK it again (Relink, RelinkRecordFails: RetriedName).
RelinkRecordFails(n, o) ==
    /\ Relinks /\ CanChange
    /\ lnk[o] /\ (~Named(o) \/ RetriedName(o)) /\ (pin[o] \/ wOpen[o])
    /\ Removed(o)
    /\ KValid(n) /\ kE[n] = Neg /\ bN[n] = NoObj
    /\ LET bb == [b EXCEPT ![o] = Changed(o, {"T"}), ![D].T = @ + 1]
           KD == KMark(KNow, D, {"T"})
       IN \E eexist \in BOOLEAN :
            StepR([bN EXCEPT ![n] = o], bb, used, [dA EXCEPT ![o] = Unknown],
                  written,
                  IF eexist THEN [kE EXCEPT ![n] = NoDentry]
                  ELSE [kE EXCEPT ![n] = o],
                  [kEV EXCEPT ![n] = ~eexist],
                  AfterChange(IF eexist THEN KDrop(KD, o)
                              ELSE KInstall(KD, o, b[o], TRUE), {D}),
                  wOpen, mapped, changes + 1, early, pin,
                  [lnk EXCEPT ![o] = eexist], [rl EXCEPT ![o] = "unrec"])

\* The rule at the later resolve that gives the row back
\* (UpsertInode's holder, ReinstateInode): the relink's.
\* known_bugs/kcache_relink_reinstated_current overrides both with the
\* code on main (kSqlReinstateInode's attrs_valid = 1, no written_ entry).
ReinstateWrittenCode(o) == RelinkWritten(o)
ReinstateWritten(o) == ReinstateWrittenCode(o)
ReinstateKeepsUnknownCode(o, wr) == RelinkKeepsUnknown(o, wr)
ReinstateKeepsUnknown(o, wr) == ReinstateKeepsUnknownCode(o, wr)

\* LOOKUP of n, which holds an object a removed record answers for (a
\* relink whose record failed): the resolve gives the nodeid its row back
\* (ReinstateInode), the record goes, and the reply carries the record's
\* fields. In the code that reply's timeout is always zero (EntryFor runs
\* while removed_ still holds the record, AttrTimeoutFor; it goes only at
\* SettleReinstated); the model gives it ReinstatedZero, which may be a
\* full timeout: more than the code allows, so a superset of its
\* behaviours.
\* The roads by which a resolve reaches that holder (LookupOrPopulate:
\* the name is unknown after the failed record, so CachedLookup misses and
\* ResolveName or PopulateDirectory reads it, UpsertInode's holder giving
\* the row back): a LOOKUP of the name, an unlink's or rename's own
\* resolve of it (RemoveChild, Rename), and a populate of D, which a
\* READDIRPLUS makes while the kernel's dentry is still valid and whose
\* entry installs the attributes. known_bugs/kcache_relink_reinstated_*
\* take one road each.
ReinstateRoads == {"lookup", "resolve", "readdirplus"}
\* dcfs's record and written_ entry after the reinstatement, and the zero
\* timeout of its reply.
ReinstatedRec(o) ==
    IF ReinstateKeepsUnknown(o, ReinstateWritten(o)) THEN Unknown ELSE b[o]
ReinstatedZero(o) ==
    (wOpen[o] \/ (Fix("unknown_until_forget") /\ ReinstateWritten(o)))
    /\ ~BugWriterAttrTimeout
LookupReinstates(n) ==
    /\ "lookup" \in ReinstateRoads
    /\ ~KValid(n) /\ bN[n] \in Objs /\ rl[bN[n]] = "unrec"
    /\ LET o == bN[n] IN
       StepR(bN, b, used, [dA EXCEPT ![o] = ReinstatedRec(o)],
             [written EXCEPT ![o] = ReinstateWritten(o)],
             [kE EXCEPT ![n] = o], [kEV EXCEPT ![n] = TRUE],
             KInstall(KNow, o, b[o], ReinstatedZero(o)), wOpen, mapped,
             changes, early, pin, lnk, [rl EXCEPT ![o] = "reinstated"])
\* The other roads: an unlink's or rename's resolve (no reply of o's
\* attributes: the request goes on to its phase 1, a step of its own
\* here), or a READDIRPLUS's populate, whose entry the kernel installs
\* (fuse_direntplus_link, fuse_change_attributes) for the inode it holds.
ResolveReinstates(o) ==
    /\ rl[o] = "unrec" /\ Named(o)
    /\ \E road \in ReinstateRoads \ {"lookup"} :
         StepR(bN, b, used, [dA EXCEPT ![o] = ReinstatedRec(o)],
               [written EXCEPT ![o] = ReinstateWritten(o)], kE, kEV,
               IF road = "readdirplus"
               THEN KInstall(KNow, o, b[o], ReinstatedZero(o)) ELSE KNow,
               wOpen, mapped, changes, early, pin, lnk,
               [rl EXCEPT ![o] = "reinstated"])

\* With BugDropBeforeChange, "drop_at_open"'s drop is made as a step of its
\* own, before the open changes dcfs's state (OpenW then requires it), and
\* other requests may be answered between.
DropEarly(n, o) ==
    /\ EarlyOpen /\ Walked(n, o) /\ ~wOpen[o] /\ o \notin early
    /\ StepE(bN, b, used, dA, written, kE, kEV, KDrop(KNow, o), wOpen,
             mapped, changes, early \cup {o})

Next ==
    \/ \E n \in Names :
          Lookup(n) \/ LookupUnread(n) \/ ExpireEntry(n) \/ Evict(n)
    \/ \E n \in Names, o \in Objs : DropEarly(n, o)
    \/ \E i \in Inodes : Getattr(i) \/ GetattrSend(i) \/ ExpireAttrs(i)
    \/ GetattrInstall
    \/ \E n \in Names, o \in Objs :
          Create(n, o) \/ CreateFails(n, o) \/ Unlink(n, o) \/ OpenW(n, o)
    \/ \E n, m \in Names, o \in Objs : Rename(n, m, o)
    \/ \E n, m \in Names, o, p \in Objs : Exchange(n, m, o, p)
    \/ \E o \in Objs :
          \/ Setattr(o) \/ SetattrFails(o) \/ Setxattr(o) \/ SetFlags(o)
          \/ Write(o) \/ Mmap(o) \/ MapStore(o) \/ Munmap(o) \/ ReleaseW(o)
          \/ Tmpfile(o) \/ Pin(o) \/ Unpin(o) \/ OpenWRemoved(o)
    \/ \E n \in Names, o \in Objs : Relink(n, o) \/ RelinkRecordFails(n, o)
    \/ \E n \in Names : LookupReinstates(n)
    \/ \E o \in Objs : ResolveReinstates(o)

Spec == Init /\ [][Next]_vars

-----------------------------------------------------------------------------
(* Properties.                                                             *)

\* What the kernel serves with no request is the backing's now: an
\* unexpired dentry, positive or negative, and each field with a value of
\* each inode it holds that is not marked stale while its timeout lasts (a
\* statx asking for that field alone is served it: fuse_update_get_attr).
KernelServesCurrent ==
    /\ \A n \in Names : KValid(n) => kE[n] = BEntry(n)
    /\ \A i \in Inodes, f \in Fields :
          kt[i] /\ f \notin kinv[i] => kv[i][f] = b[i][f]

\* dcfs's records of named objects are unknown or current (dcfs.tla's
\* CacheNeverWrong, where this model has more: mappings).
DcfsRecordsCurrent ==
    \A o \in Objs : Named(o) /\ dA[o] # Unknown => dA[o] = b[o]

\* The bookkeeping the two above rest on, with "unknown_until_forget": a
\* named object with a writable mapping is open for writing or in written_
\* (MayStoreUnseen), a relinked one included; one a removed record still
\* answers for (a relink whose record failed) has no row to keep unknown.
MappedTracked ==
    Fix("unknown_until_forget") =>
        \A o \in Objs : Named(o) /\ mapped[o] # NoMap /\ rl[o] # "unrec"
                           => wOpen[o] \/ written[o]

\* Reach witnesses (each expected violated: MC_kcache_relink_reach_*.cfg):
\* a relinked object a mapping that outlived its writable open still
\* stores to, under the rule (so MC_kcache_relink.cfg checks that case);
\* and a row given back by a resolve after a relink whose record failed.
RelinkMappedUnreached ==
    ~\E o \in Objs : rl[o] = "linked" /\ Named(o) /\ mapped[o] = Outlived
ReinstatedUnreached == ~\E o \in Objs : rl[o] = "reinstated"
\* ... and an object with two names, a relink retried after EEXIST
\* (MC_kcache_relink_retry.cfg, which has two names).
TwoNamesUnreached ==
    ~\E o \in Objs, n, m \in Names : n # m /\ bN[n] = o /\ bN[m] = o

\* (Why the relink's rule needs no flag: an object a LINK may still name,
\* lnk, was made by Tmpfile, the only step that sets lnk, in the same step
\* as its writable open and its written_ entry, so every relinked object
\* had a writable open in this run. That is the spec's text, not a
\* reachable-state property: an invariant of it would be a tautology. The
\* kernel facts it rests on are vfs_link's I_LINKABLE and O_TMPFILE's
\* write access, above.)

=============================================================================
