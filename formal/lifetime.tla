\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------------ MODULE lifetime ------------------------------
(***************************************************************************)
(* The inode lifetime model: which nodeids the kernel holds, what dcfs    *)
(* keeps for each (a database row, an in-memory removed record, the       *)
(* written-file entry and its held descriptor, open backing files), and   *)
(* when each goes. README.md ("The lifetime model") explains it; this     *)
(* comment says what is in it.                                             *)
(*                                                                         *)
(* The kernel counts the entry replies that hand out a nodeid (LOOKUP,    *)
(* CREATE, MKNOD/MKDIR/SYMLINK, LINK, TMPFILE, READDIRPLUS entries other  *)
(* than "." and "..") and gives them back with FORGET (or a FORGET_MULTI  *)
(* batch), the last one when it evicts the inode, which it does only with *)
(* no file of it open. It keeps an inode as long as it likes after the    *)
(* last close (a dentry, a working directory, an O_PATH descriptor, a     *)
(* passthrough mapping after close), and may send a FORGET of part of the *)
(* count at any time (a READDIRPLUS entry it could not link). dcfs counts *)
(* the same replies (DirCacheFS::lookups_). The rules (docs/design.md,    *)
(* "Row lifetime", "mmap after close"):                                    *)
(*  - A row is a cache record: a named object's row stays whatever the    *)
(*    kernel holds. Removing a name never deletes a row by itself: after  *)
(*    an unlink or a rename over the object (SettleRemoval), a row        *)
(*    whose object has no link left goes, unless dcfs has the object      *)
(*    open: then it stays until the last release.                         *)
(*  - If the kernel still holds the nodeid when its row goes, a removed   *)
(*    record (DirCacheFS::removed_) with a descriptor taken before the    *)
(*    backing syscall (HoldForRemoval) answers for the object until the   *)
(*    last FORGET, which closes it (RetireRemoved).                       *)
(*  - A file with a writable open in this run is in written_; its last    *)
(*    close takes an O_PATH descriptor (the held descriptor, up to a cap) *)
(*    that its last FORGET, DESTROY, or dcfs's own removal of its last    *)
(*    link drops (ReconcileWritten, RetireRemoved).                       *)
(*  - An O_TMPFILE file is a row without a name, with nlink 0 in its      *)
(*    attributes; at the start after an unclean shutdown, rows with nlink *)
(*    0 and no name are swept (ForgetUnnamedRows, review L5).      *)
(*  - An O_TMPFILE file no link has named yet may be linked also once it  *)
(*    is a removed object (RelinkRemoved; row F3004): its row comes back, *)
(*    then or at a later resolve, and it is a written file again.         *)
(*                                                                         *)
(* Invariants (the PROPERTIES section): a nodeid the kernel holds         *)
(* resolves to the object it was handed out for, or to ESTALE, never to   *)
(* another (NodeidStable), and for an object the kernel holds, never to   *)
(* ESTALE either (ReferencedServed); an object's row or removed record    *)
(* goes only once nothing references it (NotRetiredWhileReferenced); a    *)
(* held descriptor exists only for a written object whose last FORGET has *)
(* not come, and such an object keeps its written_ entry until then       *)
(* (HeldOnlyWhileWritten, WrittenUntilLastForget); no FORGET forgets more *)
(* than dcfs counted (ForgetKnown); dcfs's count is the kernel's and      *)
(* nothing it keeps outlives the kernel's references (LookupsExact,       *)
(* NothingLeaks); after a crash the kernel holds nothing and the start    *)
(* sweeps every unnamed row (KernelForgotAfterCrash, UnnamedRowsSwept).   *)
(*                                                                         *)
(* Abstractions:                                                         *)
(*  - Each request is one step, except an unlink's or rename's removal,   *)
(*    which is two (the backing syscall, then phase 3's settling of the   *)
(*    removed object) so that a crash can fall between them: dcfs serves  *)
(*    one request at a time, and the interleavings of the write-through   *)
(*    protocol are dcfs.tla's.                                             *)
(*  - One directory, names Names; objects Objs, some named at the start,  *)
(*    the others not yet created. Directories are objects that are never  *)
(*    opened (Opendir keeps nothing): their removal is a file's with no   *)
(*    open, so they are not modelled apart.                                *)
(*  - Writing: the code puts a file in written_ at a writable open        *)
(*    (DirCacheFS::BeginWriting), not at a write, so the writable Open is *)
(*    the model's write. What the reconciliation records is dcfs.tla's    *)
(*    and reval.tla's business; here only the entry and its descriptor.   *)
(*  - A crash is a daemon crash: the database keeps what it committed     *)
(*    (a power loss's rollback is dcfs.tla's), the kernel's state goes    *)
(*    (a new mount holds no nodeids), and an object nothing names or      *)
(*    holds is freed.                                                      *)
(*  - The descriptor HoldForRemoval takes, and the reopen at the last     *)
(*    release, always succeed (a failure is logged; the kernel's later    *)
(*    requests get ESTALE); the held descriptor's cap and EMFILE are a    *)
(*    nondeterministic choice at the last release.                         *)
(*  - The kernel's mapping after close is not a variable: it only delays  *)
(*    the last FORGET, which the kernel may delay anyway.                 *)
(*  - Out-of-band changes: only btrfs subvolumes made and deleted in the  *)
(*    host (OutOfBand), for their nodeids. A subvolume below SOURCE is a   *)
(*    stub (listed, refused inside), at SubNames, with a nodeid derived    *)
(*    from it and stored nowhere (row F1346; docs/plan/notes/              *)
(*    clone-of-source-plan-2026-12-15.md, slice S3): SubBase (2^63) plus   *)
(*    its tree id. Its generation (32 bits of a hash of its uuid) is       *)
(*    ident.tla's, as every generation is: here each subvolume made is    *)
(*    one of Subvols (its uuid), so one made again on a tree id is another *)
(*    object.                                                              *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS
    Objs,          \* backing objects
    Names,         \* the names of the directory
    InitBName,     \* the object at each name at the start (or None)
    MaxId,         \* rows' nodeids are 1..MaxId, handed out in order
    SubNames,      \* the names btrfs subvolumes may be at, 1..k: name m
                   \* holds the subvolume of tree id m at the start
    Subvols,       \* the subvolumes that may be made (each its own uuid)
    MaxTrees,      \* tree ids are 1..MaxTrees
    SubBase,       \* 2^63: a subvolume's nodeid is SubBase + its tree id
    MaxLookups,    \* bound on a nodeid's lookup count
    MaxOpens,      \* bound on a nodeid's open files
    MaxCrashes,    \* bound on crashes
    OutOfBand,     \* the host makes and deletes subvolumes, running or not
    DestroyWithOpens,  \* DESTROY may come with files still open
    \* Bugs, each put back by one constant (known_bugs/lifetime_*):
    BugNonFinalForgetDropsHeld, \* any FORGET ends the written_ entry
    BugNonFinalForgetDropsRec,  \* any FORGET ends the removed record
    BugNoUnnamedSweep,          \* no sweep of unnamed rows (before 23.7)
    BugForgetMultiCountsOne,    \* a FORGET_MULTI entry takes off 1
    BugTreeReuseWhileUp,        \* btrfs hands a tree id out again while
                                \* dcfs's clone keeps it mounted
    BugNoRecoveredProbe,        \* no probe of recovered rows (12.4b)
    BugSweepOnlyUnclean         \* the sweep only after a crash (12.4b)

None == "none"

Ids == 1..MaxId
Trees == 1..MaxTrees
SubIds == {SubBase + t : t \in Trees}
AllIds == Ids \cup SubIds

\* Row ids are below SubBase, so no nodeid is both (ident.tla's
\* NodeidKindsDisjoint checks the refusal of a tree id from 2^62 up that
\* makes it so, and keeps subvolumes' nodeids below the placeholders',
\* which this model leaves out); the names are numbered from 1.
ASSUME /\ MaxId < SubBase
       /\ SubNames = 1..Cardinality(SubNames)
       /\ SubNames \subseteq Trees
       /\ Cardinality(SubNames) <= Cardinality(Subvols)
       /\ Subvols \cap Objs = {}

\* The subvolumes at the start, one per name (btrfs draws a random uuid for
\* every subvolume it makes, fs/btrfs/ioctl.c:create_subvol and
\* fs/btrfs/transaction.c:create_pending_snapshot, Linux v6.18: each is its
\* own member of Subvols).
InitSv == CHOOSE f \in [SubNames -> Subvols] :
              \A m, n \in SubNames : f[m] = f[n] => m = n

-----------------------------------------------------------------------------
(* One nodeid's state: the kernel's view, then dcfs's.                     *)
(*   k     the kernel's lookup count (entry replies minus FORGETs)         *)
(*   ko    the object (or subvolume) the kernel's lookups of it were      *)
(*         handed out for, since the count last rose from 0 (checking     *)
(*         only)                                                           *)
(*   op    open files (the kernel's, each one of dcfs's open_files_; the   *)
(*         shared backing fd exists while op > 0)                          *)
(*   wo    ... of which may write (BackingFile::writable_refs)             *)
(*   wrote a writable open of it since the count last rose from 0 in this  *)
(*         run (checking only)                                             *)
(*   lk    dcfs's count of the kernel's lookups (lookups_)                 *)
(*   row   its database row exists (inodes)                                *)
(*   nl0   ... and its nlink column is 0                                   *)
(*   rec   a removed record answers for it (removed_)                      *)
(*   wr    written_: "no" entry, "nofd" (an entry without a held fd),      *)
(*         "held" (with one)                                               *)

IdStates ==
    [k : 0..MaxLookups, ko : Objs \cup Subvols \cup {None},
     op : 0..MaxOpens, wo : 0..MaxOpens, wrote : BOOLEAN,
     lk : 0..MaxLookups,
     row : BOOLEAN, nl0 : BOOLEAN, rec : BOOLEAN,
     wr : {"no", "nofd", "held"}]

Fresh == [k |-> 0, ko |-> None, op |-> 0, wo |-> 0, wrote |-> FALSE, lk |-> 0,
          row |-> FALSE, nl0 |-> FALSE, rec |-> FALSE, wr |-> "no"]

(* What each step does to one nodeid's state. The global actions below and *)
(* the trace spec (LifetimeTrace.tla) both use these.                     *)

\* An entry reply handing the nodeid out for x (DirCacheFS::ReplyEntry and
\* the other ++lookups_).
AfterLookup(s, x) ==
    [s EXCEPT !.k = @ + 1, !.lk = @ + 1,
              !.ko = IF s.k = 0 THEN x ELSE @]

\* The row a resolve or a creation records (UpsertInode): nl0 for an
\* unnamed O_TMPFILE file (RecordTmpfile).
WithRow(s, nl0) == IF s.row THEN s ELSE [s EXCEPT !.row = TRUE, !.nl0 = nl0]

\* An open (Open, or a Create's or Tmpfile's): a writable one puts it in
\* written_ (BeginWriting), unless a removed record answers for it.
AfterOpen(s, w) ==
    [s EXCEPT !.op = @ + 1, !.wo = IF w THEN @ + 1 ELSE @, !.wrote = @ \/ w,
              !.wr = IF w /\ ~s.rec /\ @ = "no" THEN "nofd" ELSE @]

\* RetireRemoved with a descriptor on the object (`held`): the row goes,
\* into a removed record if the kernel holds the nodeid; written_ lets go.
Retire(s, held) ==
    [s EXCEPT !.row = FALSE, !.nl0 = FALSE, !.wr = "no",
              !.rec = held /\ s.lk > 0]

\* A release (Release) of an open that may write iff w. The last one of a
\* row whose object has no link left retires it (delete_row), keeping the
\* shared fd for the removed record; that of a written file otherwise
\* takes the held descriptor, or none at the cap (heldOk FALSE).
MayRelease(s, w) == IF w THEN s.wo > 0 ELSE s.op > s.wo
AfterRelease(s, w, named, heldOk) ==
    LET r == [s EXCEPT !.wo = IF w THEN @ - 1 ELSE @] IN
    IF s.op > 1 THEN [r EXCEPT !.op = @ - 1]
    ELSE IF s.row /\ ~named THEN Retire([r EXCEPT !.op = 0], TRUE)
    ELSE [r EXCEPT !.op = 0,
                   !.wr = IF @ = "nofd" /\ heldOk THEN "held" ELSE @]

\* Phase 3 of a removal of one of the object's names (SettleRemoval,
\* or RetireRemoved for a directory): an open object keeps its row (its
\* attributes refreshed from the open fd: nlink 0 if no link is left);
\* otherwise the row goes if no link is left, into a removed record if
\* HoldForRemoval took a descriptor (`held`). A removed record whose object
\* the resolve gave its row back goes too, and the file is a written one
\* again (w: SettleReinstated), or a new record takes its place.
AfterSettle(s, named, held, w) ==
    LET r == IF s.rec THEN [s EXCEPT !.rec = FALSE, !.wr = w] ELSE s IN
    IF s.op > 0 THEN [r EXCEPT !.nl0 = ~named]
    ELSE IF named THEN [r EXCEPT !.nl0 = FALSE]
    ELSE Retire(s, held)

\* A FORGET of n lookups, of which dcfs takes off cnt (DropLookups): if it
\* counted fewer it logs the error and treats it as the last. The last
\* one ends the removed record and written_ entry (ReconcileWritten).
Last(s, cnt) == s.lk <= cnt
AfterForget(s, n, cnt) ==
    [s EXCEPT !.k = @ - n,
              !.ko = IF s.k = n THEN None ELSE @,
              !.wrote = IF s.k = n THEN FALSE ELSE @,
              !.lk = IF s.lk < cnt THEN 0 ELSE @ - cnt,
              !.rec = IF Last(s, cnt) \/ BugNonFinalForgetDropsRec
                      THEN FALSE ELSE @,
              !.wr = IF Last(s, cnt) \/ BugNonFinalForgetDropsHeld
                     THEN "no" ELSE @]

\* A crash or DESTROY: the kernel holds nothing any more, and dcfs's
\* memory (lookups_, removed_, written_, open files) is gone or cleared.
AfterReset(s) ==
    [s EXCEPT !.k = 0, !.ko = None, !.op = 0, !.wo = 0, !.wrote = FALSE,
              !.lk = 0, !.rec = FALSE, !.wr = "no"]

\* A removed record whose object has a name again (row F3004: a LINK of an
\* O_TMPFILE file whose record failed, LinkRemoved's Removed::named)
\* gives the nodeid its row back (ReinstateInode, RecordNamedRemoved): at a
\* resolve of the name (Lookup), and, written_ gone with it, at the last
\* FORGET and at DESTROY. A relinked object is a written file, always: it
\* is back in written_ (RelinkWr), with the removed record's descriptor as
\* its held one, or none at the cap. known_bugs/lifetime_relink_untracked
\* overrides it with the code on main, which leaves written_ alone.
RelinkWrCode(s) == IF s.wr = "no" THEN {"nofd", "held"} ELSE {s.wr}
RelinkWr(s) == RelinkWrCode(s)
\* The entry as it was: known_bugs/lifetime_relink_untracked's, and that of
\* the lifetime walk's trace configuration (trace_tests/
\* life_relink_untracked.cfg), each by RelinkWr <- RelinkWrUntracked.
RelinkWrUntracked(s) == {s.wr}
Reinstate(s, w) ==
    [s EXCEPT !.row = TRUE, !.nl0 = FALSE, !.rec = FALSE, !.wr = w]
\* The last FORGET, or DESTROY, of a nodeid whose removed record's object
\* has a name (`named`): its row back (RecordNamedRemoved).
Settled(r, s, named) ==
    IF s.rec /\ ~r.rec /\ named THEN [r EXCEPT !.row = TRUE, !.nl0 = FALSE]
    ELSE r
AfterForgetNamed(s, n, cnt, named) == Settled(AfterForget(s, n, cnt), s, named)
AfterDestroy(s, named) == Settled(AfterReset(s), s, named)

\* The start's probe of a recovered row by handle (ProbeRecoveredRows): its
\* row goes if the object has no link left (`gone`).
AfterProbe(s, gone) ==
    IF s.row /\ gone THEN [s EXCEPT !.row = FALSE, !.nl0 = FALSE] ELSE s

\* The start's sweep (ForgetUnnamedRows): a row with nlink 0 and no
\* name goes. (On another boot it stays until its handle is asked:
\* DoubtUnlinkedRows, gone_rows.tla.)
AfterSweep(s, named) ==
    IF s.row /\ s.nl0 /\ ~named THEN [s EXCEPT !.row = FALSE, !.nl0 = FALSE]
    ELSE s

-----------------------------------------------------------------------------

VARIABLES
    st,       \* st[i]: nodeid i's state (IdStates)
    obj,      \* obj[i]: the object row i was made for (fixed once made)
    nextId,   \* the next row id (AUTOINCREMENT: never handed out twice)
    sv,       \* sv[m]: the subvolume at name m, or None (the host's btrfs)
    treeOf,   \* treeOf[s]: subvolume s's tree id, or 0 until it is made
    nextTree, \* the next tree id btrfs hands out (btrfs_get_free_objectid)
    bName,    \* the backing directory: the object at each name, or None
    bState,   \* each object: "unborn", "alive" or "dead" (freed)
    pend,     \* the removal between its syscall and its phase 3
    run,      \* "up", "down" (after a crash or DESTROY), or "probing" (a
              \* start probing the rows recovery found dirty, before it
              \* serves)
    clean,    \* the last run shut down cleanly (the clean-shutdown flag)
    crashes,  \* crashes so far (for the bound)
    cut,      \* the removal a crash cut between its syscall and its phase 3
              \* (its row is in the dirty set at the next start), or 0
    carried,  \* whether that row is one this run carries from an orderly stop
    queued,   \* the rows the start still has to probe (ProbeRecoveredRows's
              \* list, in memory)
    left,     \* the rows whose probe said ESTALE (history)
    forgetErr, \* a FORGET forgot more than dcfs counted (history)
    lnkO      \* the objects an O_TMPFILE made that no link has named yet:
              \* the kernel's I_LINKABLE, without which a LINK of an object
              \* with no name left fails (fs/namei.c:vfs_link, Linux
              \* v7.3-rc7 and v6.12; kcache.tla, "Removed objects and the
              \* relink")

subVars == <<sv, treeOf, nextTree>>
crashVars == <<crashes, cut, queued, carried, left>>
vars == <<st, obj, nextId, subVars, bName, bState, pend, run, clean,
          crashVars, forgetErr, lnkO>>

NoPend == [id |-> 0, held |-> FALSE]

TypeOK ==
    /\ st \in [AllIds -> IdStates]
    /\ obj \in [Ids -> Objs \cup {None}]
    /\ nextId \in 1..(MaxId + 1)
    /\ sv \in [SubNames -> Subvols \cup {None}]
    /\ treeOf \in [Subvols -> 0..MaxTrees]
    /\ nextTree \in 1..(MaxTrees + 1)
    /\ bName \in [Names -> Objs \cup {None}]
    /\ bState \in [Objs -> {"unborn", "alive", "dead"}]
    /\ pend \in [id : Ids \cup {0}, held : BOOLEAN]
    /\ run \in {"up", "down", "probing"}
    /\ clean \in BOOLEAN
    /\ crashes \in 0..MaxCrashes
    /\ cut \in Ids \cup {0}
    /\ carried \in BOOLEAN /\ (carried => cut # 0)
    /\ left \subseteq Ids
    /\ queued \subseteq Ids
    /\ forgetErr \in BOOLEAN
    /\ lnkO \subseteq Objs

Named(o) == \E n \in Names : bName[n] = o
\* The row of o, if any (rows are unique per object: UpsertInode).
RowsOf(o) == {i \in Ids : st[i].row /\ obj[i] = o}

\* What dcfs answers a request for nodeid i with: the removed record's
\* object, the row's while open_by_handle_at reaches it (while it is not
\* freed), the live subvolume with a subvolume nodeid's tree id (nothing
\* stored: S5a's live probe, S5b's open by tree id), or ESTALE.
SubId(s) == SubBase + treeOf[s]
Resolve(i) ==
    IF i \in SubIds
    THEN IF \E m \in SubNames : sv[m] # None /\ SubId(sv[m]) = i
         THEN sv[CHOOSE m \in SubNames : sv[m] # None /\ SubId(sv[m]) = i]
         ELSE "estale"
    ELSE IF st[i].rec THEN obj[i]
    ELSE IF st[i].row /\ bState[obj[i]] = "alive" THEN obj[i]
    ELSE "estale"

\* The tree ids of the live subvolumes, and the highest (0 for none).
Max(S) == CHOOSE x \in S : \A y \in S : y <= x
LiveTrees == {treeOf[sv[m]] : m \in {x \in SubNames : sv[x] # None}}
LiveTreeMax == Max(LiveTrees \cup {0})

\* After a step: an object that nothing names and no descriptor of dcfs's
\* holds (an open file, a held descriptor, a removed record's, or the one
\* HoldForRemoval took for the removal in flight) is freed. `bs` is the
\* step's own change of the objects' states.
PinnedNext(o) ==
    \E i \in Ids :
        /\ obj'[i] = o
        /\ \/ st'[i].op > 0 \/ st'[i].wr = "held" \/ st'[i].rec
           \/ (pend'.id = i /\ pend'.held)
Freed(bs) ==
    bState' = [o \in Objs |->
                 IF bs[o] = "alive" /\ ~(\E n \in Names : bName'[n] = o)
                    /\ ~PinnedNext(o)
                 THEN "dead" ELSE bs[o]]

Init ==
    /\ st = [i \in AllIds |-> Fresh]
    /\ obj = [i \in Ids |-> None]
    /\ nextId = 1
    /\ sv = InitSv
    /\ treeOf = [s \in Subvols |->
                    IF \E m \in SubNames : InitSv[m] = s
                    THEN CHOOSE m \in SubNames : InitSv[m] = s ELSE 0]
    /\ nextTree = Cardinality(SubNames) + 1
    /\ bName = InitBName
    /\ bState = [o \in Objs |->
                   IF \E n \in Names : InitBName[n] = o
                   THEN "alive" ELSE "unborn"]
    /\ pend = NoPend
    /\ run = "up"
    /\ clean = TRUE
    /\ crashes = 0
    /\ cut = 0 /\ carried = FALSE
    /\ queued = {} /\ left = {}
    /\ forgetErr = FALSE
    /\ lnkO = {}

\* A request may start: the daemon is up and no removal is half done.
Up == run = "up" /\ pend = NoPend

\* Nodeid i is o's row, found or made by a resolve (LookupOrPopulate,
\* ResolveName: a new row takes the next id).
RowFor(o, i) ==
    \/ /\ st[i].row /\ obj[i] = o
       /\ UNCHANGED <<obj, nextId>>
    \/ /\ RowsOf(o) = {} /\ i = nextId
       /\ obj' = [obj EXCEPT ![i] = o]
       /\ nextId' = nextId + 1

-----------------------------------------------------------------------------
(* Requests.                                                               *)

\* LOOKUP of n (or a READDIRPLUS entry): its row, found or made, handed out;
\* or, for an object a removed record answers for (a relink whose record
\* failed), that nodeid's row given back (UpsertInode's holder,
\* ReinstateInode: Reinstate).
RecOf(o) == {i \in Ids : st[i].rec /\ obj[i] = o}
Lookup(n) ==
    /\ Up /\ bName[n] # None
    /\ IF RecOf(bName[n]) # {}
       THEN /\ \E i \in RecOf(bName[n]) : \E w \in RelinkWr(st[i]) :
                 /\ st[i].k < MaxLookups
                 /\ st' = [st EXCEPT ![i] = AfterLookup(Reinstate(@, w),
                                                        bName[n])]
            /\ UNCHANGED <<obj, nextId>>
       ELSE \E i \in Ids :
              /\ RowFor(bName[n], i)
              /\ st[i].k < MaxLookups
              /\ st' = [st EXCEPT ![i] = AfterLookup(WithRow(@, FALSE),
                                                     bName[n])]
    /\ UNCHANGED <<subVars, bName, bState, pend, run, clean, crashVars,
                   forgetErr, lnkO>>

\* CREATE of n (open, writable or not): a new object, its new row.
Create(n, w) ==
    /\ Up /\ bName[n] = None /\ nextId \in Ids
    /\ \E o \in Objs : bState[o] = "unborn"
    /\ LET o == CHOOSE o \in Objs : bState[o] = "unborn"
           i == nextId
       IN /\ obj' = [obj EXCEPT ![i] = o]
          /\ nextId' = nextId + 1
          /\ bName' = [bName EXCEPT ![n] = o]
          /\ bState' = [bState EXCEPT ![o] = "alive"]
          /\ st' = [st EXCEPT ![i] = AfterOpen(AfterLookup(WithRow(@, FALSE),
                                                           o), w)]
    /\ UNCHANGED <<subVars, pend, run, clean, crashVars, forgetErr, lnkO>>

\* TMPFILE (DirCacheFS::Tmpfile): a new unnamed object, open for writing,
\* recorded as a row without a dentry, nlink 0.
Tmpfile ==
    /\ Up /\ nextId \in Ids
    /\ \E o \in Objs : bState[o] = "unborn"
    /\ LET o == CHOOSE o \in Objs : bState[o] = "unborn"
           i == nextId
       IN /\ obj' = [obj EXCEPT ![i] = o]
          /\ nextId' = nextId + 1
          /\ bState' = [bState EXCEPT ![o] = "alive"]
          /\ st' = [st EXCEPT ![i] = AfterOpen(AfterLookup(WithRow(@, TRUE),
                                                           o), TRUE)]
          /\ lnkO' = lnkO \cup {o}
    /\ UNCHANGED <<subVars, bName, pend, run, clean, crashVars, forgetErr>>

\* LINK of nodeid i to n: a second name, or the first of an O_TMPFILE file
\* (its attributes refreshed: nlink 1). A link of an object with no name
\* left that is not I_LINKABLE is refused by the kernel (no step);
\* RelinkRemoved is that of a removed object.
Link(i, n) ==
    /\ Up /\ st[i].row /\ st[i].k > 0 /\ st[i].k < MaxLookups
    /\ bName[n] = None /\ bState[obj[i]] = "alive"
    /\ Named(obj[i]) \/ obj[i] \in lnkO
    /\ bName' = [bName EXCEPT ![n] = obj[i]]
    /\ st' = [st EXCEPT ![i] = AfterLookup([@ EXCEPT !.nl0 = FALSE], obj[i])]
    /\ lnkO' = lnkO \ {obj[i]}
    /\ UNCHANGED <<obj, nextId, subVars, bState, pend, run, clean, crashVars,
                   forgetErr>>

\* LINK of nodeid i, a removed object (DirCacheFS::LinkRemoved; row F3004),
\* to n: the linkat succeeds for an I_LINKABLE object only. Then
\* RecordRelinked gives it its row back (Reinstate) and the reply hands the
\* nodeid out; or the record fails: the removed record stays and notes the
\* name (Removed::named), and the reply hands the nodeid out ("entry",
\* the row's last attributes with no timeout) or is EEXIST
\* (LinkNotCompleted, no lookup counted). The kernel clears I_LINKABLE
\* only on success (fs/namei.c:vfs_link), so after EEXIST the object,
\* named once on the backing, may be LINKed again: LinkRemoved again (the
\* record, noted named, is still there), a second name.
RelinkRemoved(i, n) ==
    /\ Up /\ st[i].rec /\ st[i].k < MaxLookups
    /\ bName[n] = None /\ obj[i] \in lnkO
    /\ bName' = [bName EXCEPT ![n] = obj[i]]
    /\ \E how \in {"recorded", "entry", "eexist"}, w \in RelinkWr(st[i]) :
         /\ st' = [st EXCEPT ![i] = CASE how = "recorded" ->
                                          AfterLookup(Reinstate(@, w), obj[i])
                                     [] how = "entry" -> AfterLookup(@, obj[i])
                                     [] OTHER -> @]
         /\ lnkO' = IF how = "eexist" THEN lnkO ELSE lnkO \ {obj[i]}
    /\ UNCHANGED <<obj, nextId, subVars, bState, pend, run, clean, crashVars,
                   forgetErr>>

\* OPEN of a nodeid the kernel holds, writable or not: of a row, or of a
\* removed object through its record (an open of /proc/<pid>/fd/<n>).
Open(i, w) ==
    /\ Up /\ st[i].k > 0 /\ st[i].op < MaxOpens /\ Resolve(i) # "estale"
    /\ st' = [st EXCEPT ![i] = AfterOpen(@, w)]
    /\ UNCHANGED <<obj, nextId, subVars, bName, bState, pend, run, clean,
                   crashVars, forgetErr, lnkO>>

\* RELEASE of an open of nodeid i that may write iff w.
Release(i, w) ==
    /\ Up /\ st[i].op > 0 /\ MayRelease(st[i], w)
    /\ \E heldOk \in BOOLEAN :
         st' = [st EXCEPT ![i] = AfterRelease(@, w, Named(obj[i]), heldOk)]
    /\ UNCHANGED <<obj, nextId, subVars, bName, pend, run, clean, crashVars,
                   forgetErr, lnkO>>
    /\ Freed(bState)

\* An UNLINK of n (src = None), or a RENAME of src over n: the resolve
\* (which may record a row, or give a removed record's object its row
\* back: the record goes at the request's end, Settle), HoldForRemoval if the kernel holds the
\* nodeid, and the backing syscall. Phase 3 is Settle.
Remove(n, src) ==
    /\ Up /\ bName[n] # None
    /\ IF src = None THEN TRUE
       ELSE src # n /\ bName[src] \notin {None, bName[n]}
    /\ \E i \in Ids :
         /\ IF RecOf(bName[n]) # {}
            THEN i \in RecOf(bName[n]) /\ UNCHANGED <<obj, nextId>>
            ELSE RowFor(bName[n], i)
         /\ st' = [st EXCEPT ![i] = WithRow(@, FALSE)]
         /\ pend' = [id |-> i, held |-> st[i].lk > 0]
    /\ bName' = IF src = None THEN [bName EXCEPT ![n] = None]
                ELSE [bName EXCEPT ![n] = bName[src], ![src] = None]
    /\ UNCHANGED <<subVars, run, clean, crashVars, forgetErr, lnkO>>
    /\ Freed(bState)

\* Phase 3 of the removal: SettleRemoval (RefreshAfterRename for a
\* rename's replaced object).
Settle ==
    /\ run = "up" /\ pend # NoPend
    /\ \E w \in IF st[pend.id].rec THEN RelinkWr(st[pend.id]) ELSE {"no"} :
         st' = [st EXCEPT ![pend.id] = AfterSettle(@, Named(obj[pend.id]),
                                                   pend.held, w)]
    /\ pend' = NoPend
    /\ UNCHANGED <<obj, nextId, subVars, bName, run, clean, crashVars,
                   forgetErr, lnkO>>
    /\ Freed(bState)

\* The kernel may FORGET n of a nodeid's lookups (its state s), all of them
\* only once no file of it is open (it evicts the inode).
MayForgetS(s, n) ==
    /\ 1 <= n /\ n <= s.k
    /\ n = s.k => s.op = 0
MayForget(i, n) == MayForgetS(st[i], n)

\* I_LINKABLE is the kernel inode's: an object whose nodeid the kernel no
\* longer holds (its last FORGET) loses it; a later lookup makes a new
\* inode, with the object's link count.
LinkableKept ==
    lnkO' = {o \in lnkO : \E i \in Ids : obj[i] = o /\ st'[i].k > 0}

\* FORGET (DirCacheFS::Forget).
Forget(i, n) ==
    /\ Up /\ MayForget(i, n)
    /\ st' = [st EXCEPT ![i] = AfterForgetNamed(@, n, n, Named(obj[i]))]
    /\ forgetErr' = (forgetErr \/ st[i].lk < n)
    /\ LinkableKept
    /\ UNCHANGED <<obj, nextId, subVars, bName, pend, run, clean, crashVars>>
    /\ Freed(bState)

\* FORGET_MULTI (DirCacheFS::ForgetMulti): f[i] lookups of each nodeid i in
\* its domain, in one step. The kernel may name a nodeid twice in one batch
\* (each forget it queues is its own entry of the FIFO fuse_dequeue_forget
\* takes a batch from, fs/fuse/dev.c, Linux v7.3-rc7 and v6.12: a dentry
\* revalidation's forget, fs/fuse/dir.c:fuse_dentry_revalidate, beside the
\* inode's eviction's, fs/fuse/inode.c:fuse_evict_inode); dcfs takes such
\* entries off one after the other, which is this step and a Forget of the
\* nodeid, with no step of the kernel's between (row F3027).
Counted(n) == IF BugForgetMultiCountsOne THEN 1 ELSE n
ForgetMulti(f) ==
    /\ Up /\ \A i \in DOMAIN f : MayForget(i, f[i])
    /\ st' = [i \in AllIds |->
                IF i \in DOMAIN f
                THEN AfterForgetNamed(st[i], f[i], Counted(f[i]),
                                      i \in Ids /\ Named(obj[i]))
                ELSE st[i]]
    /\ forgetErr' = (forgetErr \/ \E i \in DOMAIN f : st[i].lk < Counted(f[i]))
    /\ LinkableKept
    /\ UNCHANGED <<obj, nextId, subVars, bName, pend, run, clean, crashVars>>
    /\ Freed(bState)

\* DESTROY (DirCacheFS::Destroy), then FinishRun: the kernel let go of
\* everything (it sends no FORGETs at unmount). With DestroyWithOpens,
\* files may still be open (SIGTERM, or a lazy unmount: libfuse aborts the
\* connection); dcfs exits and closes them. Destroy stops counting every
\* open as open, a writable one included: it ends its writes (EndWriting),
\* leaving its attributes unknown as BeginWriting's phase 1 made them. Here
\* the shutdown is always clean. The code records one that leaves a writer to
\* the dead mount as not clean, on purpose (dcfs_steps.tla, StopKeepsF;
\* known_bugs/stop_clears_writer_row), which this model leaves out: the next
\* start then recovers more rows, and no row's lifetime differs.
Destroy ==
    /\ Up /\ (DestroyWithOpens \/ \A i \in AllIds : st[i].op = 0)
    /\ st' = [i \in AllIds |-> AfterDestroy(st[i], i \in Ids /\ Named(obj[i]))]
    /\ run' = "down"
    /\ clean' = TRUE
    /\ lnkO' = {}
    /\ UNCHANGED <<obj, nextId, subVars, bName, pend, crashVars, forgetErr>>
    /\ Freed(bState)

\* The daemon crashes, possibly between a removal's syscall and its phase
\* 3, or while the start probes the recovered rows (step 12.6: a crash
\* during recovery). The database keeps its rows.
Crash ==
    /\ run \in {"up", "probing"} /\ crashes < MaxCrashes
    /\ st' = [i \in AllIds |-> AfterReset(st[i])]
    /\ pend' = NoPend
    /\ run' = "down" /\ clean' = FALSE /\ crashes' = crashes + 1
    \* A recovered row stays in cut (dirty) while the run serves, until
    \* SyncPoint (step 12.6b); a crash with a removal pending overwrites it
    \* with pend.id, which under-approximates: the code keeps both dirty and
    \* probes a superset, and a probe deletes only rows of freed objects.
    /\ cut' = IF pend.id # 0 THEN pend.id ELSE cut
    \* (A removal's phase 1 marks its rows: none of them is carried any
    \* more. dcfs_base.tla, TouchRow.)
    /\ carried' = (carried /\ pend.id = 0)
    /\ queued' = {}
    /\ lnkO' = {}
    /\ UNCHANGED <<obj, nextId, subVars, bName, left, forgetErr>>
    /\ Freed(bState)

\* The next start (StartRun): at every start, the sweep of unnamed rows
\* (ForgetUnnamedRows; BugSweepOnlyUnclean puts back its running
\* only after an unclean shutdown, before step 12.4b); after an unclean
\* shutdown, the rows recovery found dirty are listed for ProbeRecoveredRows
\* (the row of a removal the crash cut; the code lists every dirty row,
\* which changes nothing for the others). Since step 12.6b they stay in the
\* dirty set until a sync point (SyncPoint), so a crash during the probe
\* leaves them to the next start. The start makes its clone of SOURCE
\* again; the btrfs superblock may have been mounted again since the last
\* run (nothing held it), and a new mount hands tree ids out from past the
\* highest objectid in its root tree (fs/btrfs/disk-io.c:
\* btrfs_init_root_free_objectid, Linux v6.18), which a deleted
\* subvolume's tree id may no longer be once its root item is cleaned up:
\* NewTreeCounter.
NewTreeCounter ==
    nextTree' \in {nextTree, LiveTreeMax + 1}
\* After a clean shutdown the row may still be dirty (the stop makes no
\* sync point: russ, 2026-12-22), and the start either carries it (the
\* same boot and instance of the backing: StartRun's StartTrusts), probing
\* nothing and keeping it dirty, or recovers and probes it (a reboot,
\* another instance, a live dead connection): either may come. So it is
\* after a crash of a run that carried it so and did not touch it
\* (`carried`; dcfs_steps.tla, CarriedAcross).
RestartWith(forget) ==
    /\ run = "down"
    /\ LET q == IF BugNoRecoveredProbe \/ cut = 0 THEN {} ELSE {cut}
       IN /\ queued' \in IF clean \/ carried THEN {{}, q} ELSE {q}
          /\ run' = IF queued' = {} THEN "up" ELSE "probing"
          /\ cut' = IF forget \/ q = {} THEN 0 ELSE cut
          /\ carried' = (cut' # 0 /\ queued' = {})
    /\ st' = [i \in AllIds |->
                IF i \notin Ids THEN st[i]
                ELSE IF BugNoUnnamedSweep \/ (clean /\ BugSweepOnlyUnclean)
                     THEN st[i] ELSE AfterSweep(st[i], Named(obj[i]))]
    /\ NewTreeCounter
    /\ UNCHANGED <<obj, nextId, sv, treeOf, bName, bState, pend, clean,
                   crashes, left, forgetErr, lnkO>>
Restart == RestartWith(FALSE)

\* Not the code since step 12.6b (known_bugs/lifetime_probe_list_in_memory,
\* put in by Restart <- RestartForgetsProbeList): RecoverDirty emptied the
\* dirty set before the probe, which worked from its list in memory.
RestartForgetsProbeList == RestartWith(TRUE)

\* Startup's probe of one listed row by handle
\* (ProbeRecoveredRows). Of a removed object the backing says that it has no
\* link left (something else has it open), and the row goes; or ESTALE, as it
\* may of a live one that the disk cannot read, and the row stays.
ProbeRow(i) ==
    /\ run = "probing" /\ i \in queued
    /\ \E gone \in {FALSE, bState[obj[i]] = "dead"} :
         /\ st' = [st EXCEPT ![i] = AfterProbe(@, gone)]
         /\ left' = IF gone \/ ~st[i].row THEN left ELSE left \cup {i}
    /\ queued' = queued \ {i}
    /\ UNCHANGED <<obj, nextId, subVars, bName, bState, pend, run, clean,
                   crashes, cut, carried, forgetErr, lnkO>>

\* ... then the daemon serves; the probed rows stay dirty.
ProbesDone ==
    /\ run = "probing" /\ queued = {}
    /\ run' = "up"
    /\ UNCHANGED <<st, obj, nextId, subVars, bName, bState, pend, clean,
                   crashes, cut, queued, carried, left, forgetErr, lnkO>>

\* A sync point (SyncBacking: syncfs, then ClearDirty) while serving takes
\* the recovered row out of the dirty set.
SyncPoint ==
    /\ Up /\ cut # 0 /\ cut' = 0 /\ carried' = FALSE
    /\ UNCHANGED <<st, obj, nextId, subVars, bName, bState, pend, run, clean,
                   crashes, queued, left, forgetErr, lnkO>>

-----------------------------------------------------------------------------
(* Subvolumes (row F1346; the plan's slice S3): a subvolume at a name of  *)
(* SubNames is a stub with the nodeid SubBase + its tree id, derived at    *)
(* each probe and stored nowhere, so nothing a power loss or a wipe rolls  *)
(* back can hand it out again. Its nodeid stands for one subvolume while  *)
(* dcfs runs because btrfs hands a tree id out once while its superblock  *)
(* is mounted (fs/btrfs/disk-io.c:btrfs_get_free_objectid only counts up, *)
(* Linux v6.18; kernel_facts_btrfs_subvol_test's B6 pins it), and dcfs's   *)
(* clone keeps it mounted while dcfs runs. BugTreeReuseWhileUp takes that  *)
(* away: a tree id no live subvolume has may be handed out again at any   *)
(* time.                                                                   *)

\* LOOKUP of the subvolume at m (or a READDIRPLUS entry): its derived
\* nodeid handed out.
LookupSub(m) ==
    /\ Up /\ sv[m] # None /\ st[SubId(sv[m])].k < MaxLookups
    /\ st' = [st EXCEPT ![SubId(sv[m])] = AfterLookup(@, sv[m])]
    /\ UNCHANGED <<obj, nextId, subVars, bName, bState, pend, run, clean,
                   crashVars, forgetErr, lnkO>>

\* With OutOfBand, the host deletes the subvolume at m (btrfs subvolume
\* delete; dcfs refuses RMDIR of a stub, EBUSY), running or not: its
\* nodeid resolves to ESTALE (the live probe finds no subvolume of its
\* tree id).
SubDeleted(m) ==
    /\ OutOfBand /\ sv[m] # None
    /\ sv' = [sv EXCEPT ![m] = None]
    /\ UNCHANGED <<treeOf, nextTree, st, obj, nextId, bName, bState, pend, run,
                   clean, crashVars, forgetErr, lnkO>>

\* ... or makes one at m, with a new uuid, on the next tree id btrfs hands
\* out; with BugTreeReuseWhileUp on any tree id no live subvolume has.
SubMade(m) ==
    /\ OutOfBand /\ sv[m] = None /\ \E s \in Subvols : treeOf[s] = 0
    /\ LET s == CHOOSE s \in Subvols : treeOf[s] = 0 IN
       \E t \in (IF BugTreeReuseWhileUp THEN Trees \ LiveTrees
                ELSE {nextTree} \cap Trees) :
         /\ sv' = [sv EXCEPT ![m] = s]
         /\ treeOf' = [treeOf EXCEPT ![s] = t]
         /\ nextTree' = Max({nextTree, t + 1})
    /\ UNCHANGED <<st, obj, nextId, bName, bState, pend, run, clean,
                   crashVars, forgetErr, lnkO>>

-----------------------------------------------------------------------------

Next ==
    \/ \E n \in Names : Lookup(n)
    \/ \E n \in Names, w \in BOOLEAN : Create(n, w)
    \/ Tmpfile
    \/ \E i \in Ids, n \in Names : Link(i, n) \/ RelinkRemoved(i, n)
    \/ \E i \in Ids, w \in BOOLEAN : Open(i, w)
    \/ \E i \in Ids, w \in BOOLEAN : Release(i, w)
    \/ \E n \in Names, src \in Names \cup {None} : Remove(n, src)
    \/ Settle
    \/ \E i \in AllIds, n \in 1..MaxLookups : Forget(i, n)
    \/ \E ids \in (SUBSET {i \in AllIds : st[i].k > 0}) \ {{}} :
         \E f \in [ids -> 1..MaxLookups] : ForgetMulti(f)
    \/ Destroy
    \/ Crash
    \/ Restart
    \/ \E i \in Ids : ProbeRow(i)
    \/ ProbesDone \/ SyncPoint
    \/ \E m \in SubNames : LookupSub(m) \/ SubDeleted(m) \/ SubMade(m)

Spec == Init /\ [][Next]_vars

-----------------------------------------------------------------------------
(* Properties.                                                             *)

\* (1) A nodeid the kernel holds resolves to the object it was handed out
\* for, or to ESTALE: never to another (no live nodeid is handed out
\* again, subvolumes' derived ones included).
NodeidStable ==
    \A i \in AllIds : st[i].k > 0 => Resolve(i) \in {st[i].ko, "estale"}

\* ... and never to ESTALE either: the kernel's reference keeps a removed
\* object reachable, as on a local filesystem (step 23.2). Not for a
\* subvolume the host deleted (OutOfBand): ESTALE is its answer.
ReferencedServed ==
    \A i \in AllIds :
        st[i].k > 0 /\ (i \in Ids \/ ~OutOfBand) => Resolve(i) = st[i].ko

\* (2) An object's row or removed record goes only when the kernel holds
\* no lookup of it, no file of it is open and no held descriptor is
\* left; a removed record stands in for a row, never beside one but in a
\* removal whose resolve gave the row back.
NotRetiredWhileReferenced ==
    \A i \in Ids :
        /\ (st[i].k > 0 \/ st[i].op > 0 \/ st[i].wr = "held")
             => (st[i].row \/ st[i].rec)
        /\ st[i].rec => ~st[i].row \/ pend.id = i

\* (3) A written_ entry (and so a held descriptor) exists only for a file
\* with a writable open since the kernel's count last rose from 0, whose
\* last FORGET has not come, and which still has its row (dcfs's own
\* removal of its last link drops it) ...
HeldOnlyWhileWritten ==
    \A i \in Ids :
        st[i].wr # "no" => st[i].wrote /\ st[i].k > 0 /\ st[i].row

\* ... and such a file keeps it until its last FORGET, which is the only
\* later event at which a store through a mapping after close can be seen.
\* (One whose removed record is still there is RemovedIdentities's to tell.)
WrittenUntilLastForget ==
    \A i \in Ids :
        st[i].wrote /\ st[i].row /\ ~st[i].rec => st[i].wr # "no"

\* (4) No FORGET forgets a lookup dcfs did not count (DropLookups's error:
\* a FORGET of a nodeid dcfs does not know).
ForgetKnown ==
    /\ ~forgetErr
    /\ \A i \in AllIds : st[i].k <= st[i].lk

\* (5) dcfs's count is the kernel's, and what it keeps for a nodeid
\* (removed record, written_ entry, held descriptor) is bounded by what
\* the kernel holds: nothing outlives the last FORGET.
LookupsExact == \A i \in AllIds : st[i].lk = st[i].k
NothingLeaks ==
    \A i \in AllIds : (st[i].rec \/ st[i].wr # "no") => st[i].k > 0

\* (6) After a crash the kernel holds nothing and dcfs's memory is empty;
\* once started, no row with nlink 0 and no name is left that nothing has
\* open (the rows whose last release never came).
KernelForgotAfterCrash ==
    run = "down" =>
        \A i \in AllIds : st[i].k = 0 /\ st[i].op = 0 /\ st[i].lk = 0
                          /\ ~st[i].rec /\ st[i].wr = "no"
UnnamedRowsSwept ==
    Up => \A i \in Ids :
            st[i].row /\ st[i].nl0 /\ ~Named(obj[i]) => st[i].op > 0

\* Stronger than UnnamedRowsSwept (formal/findings/): no row is left of an
\* object that has been freed, but one whose probe could not tell.
RowsNameLiveObjects ==
    Up => \A i \in Ids \ left : st[i].row => bState[obj[i]] = "alive"

\* (7) Recovery is idempotent (FSCQ's crash condition for recovery, step
\* 12.6): what the start still has to do is durable, so that a crash
\* during recovery leaves it to the next start: every row still to be
\* probed is still in the dirty set (cut). Since step 12.6b
\* (known_bugs/lifetime_probe_list_in_memory: before it).
RecoveryIdempotent == \A i \in queued : i = cut

=============================================================================
