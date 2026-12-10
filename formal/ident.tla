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
(* drawn when the row is made (cache::UpsertInode); a row records the     *)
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
(* (SameIdentity: two filesystems exported under one fsid number); the    *)
(* server may be out (ServerDown, ServerUp: requests reach                *)
(* nothing, EIO, and no row goes for it) and may come back with new       *)
(* handles (VolatileHandles); under Phase 14 an NFS client cannot open a  *)
(* nodeid without a row by its number (OpenByIno = FALSE).                *)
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
(* (NoBadInode).                                                           *)
(*                                                                         *)
(* Abstractions:                                                           *)
(*  - One directory, names Names; objects Objs, each with a fixed inode   *)
(*    number (InoOf: two objects with one number are a recycling) and a   *)
(*    generation and birth time unique to it (GenOf). What dcfs can see   *)
(*    of them is Evidence: the generation in the handle (ext4, xfs,       *)
(*    btrfs), FS_IOC_GETVERSION (regular files and directories on those),  *)
(*    the birth time. 0 is "unknown"; ZeroBt is the code's known 0 (the   *)
(*    epoch). A probe may report a birth time omitted or poisoned          *)
(*    (BtimeMayDrop: STATX_BTIME clear, with or without a dummy).          *)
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
(*    filesystem keeps what it did (dcfs.tla's crash states cover the     *)
(*    rest). A cache wipe happens while dcfs is stopped.                  *)
(*  - The root (nodeid 1, generation 0) is modelled only by its birth    *)
(*    time (rootBt), which the start compares with the root row's.         *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS
    Objs,          \* backing objects (files and directories, and Boundaries)
    Names,         \* the names of the directory
    InitBName,     \* the object at each name at the start (or None)
    InoOf,         \* each object's inode number
    GenOf,         \* each object's generation (and birth time): unique
    Boundaries,    \* objects that are another filesystem's root (refused)
    Evidence,      \* what identifies an object besides its inode number:
                   \* a subset of {"handle_gen", "getversion", "btime"}
    MaxRowId,      \* rows' nodeids are 1..MaxRowId (today)
    StubIds,       \* boundary stubs' nodeids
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
    BugStubGenFixed,   \* a stub's generation is not drawn afresh
    BugRowIdFromMax,   \* a row's id is MAX(id) + 1, not AUTOINCREMENT
    BugNoSourceCheck,  \* the start does not compare the backing's identity
    BugForgetOnError,  \* a row goes on any error from the backing, not only
                       \* on an ESTALE the parent check confirms
    BugUnconfirmedEstale, \* a row goes on an ESTALE the parent check could
                       \* not confirm (today's code at depth two, 14.10b)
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

Files == Objs \ Boundaries
\* The objects only the other backing has (Swap brings them).
SwapObjs == {SwapBName[n] : n \in Names} \ {None}
RowIds == 1..MaxRowId
Inos == {InoOf[o] : o \in Files}
\* The nodeids of files and directories: row ids, or (Phase 14) inode numbers.
Ids == IF Target THEN Inos ELSE RowIds
AllIds == Ids \cup StubIds

Max(S) == CHOOSE x \in S : \A y \in S : y <= x
Min(S) == CHOOSE x \in S : \A y \in S : x <= y

-----------------------------------------------------------------------------
(* What dcfs can see of an object (backing::ProbeObject): its inode number *)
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

\* A row (inodes, or stubs): `obj` is the object it was made for (or, for a
\* stub, its name: a stub stands for the refused name), and `bobj` the
\* boundary a stub was last refused for, checking only. `tm` is the
\* boundary whose access, modification and change times a stub holds, or
\* Epoch, and `tmEver` whether it has held a boundary's (both checking
\* only, and stubs only: an inode row's times are not modeled).
Epoch == "epoch"
NoRow == [ex |-> FALSE, stub |-> FALSE, obj |-> None, ino |-> 0, hino |-> 0,
          hgen |-> 0, hep |-> 0, gen |-> 0, bt |-> 0, fgen |-> 0,
          name |-> None, bobj |-> None, tm |-> None, tmEver |-> FALSE]
FileRow(x, i, g) ==
    [ex |-> TRUE, stub |-> FALSE, obj |-> x, ino |-> i.ino, hino |-> i.hino,
     hgen |-> i.hgen, hep |-> i.hep, gen |-> i.gen,
     bt |-> Written(0, i, "upsert_raw" \in BtimeBugs, TRUE), fgen |-> g,
     name |-> None, bobj |-> None, tm |-> None, tmEver |-> FALSE]
StubRow(n, g) == [NoRow EXCEPT !.ex = TRUE, !.stub = TRUE, !.obj = n,
                               !.fgen = g, !.name = n]

\* A kernel inode: the generation it was made with, and the object (or
\* refused name) of the reply that made it (checking only).
NoK == [held |-> FALSE, gen |-> 0, obj |-> None]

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
    rows,      \* rows[r]: nodeid r's row (inodes or stubs), or NoRow
    nextId,    \* the next row id (AUTOINCREMENT)
    stubHigh,  \* the highest stub nodeid handed out (last_stub_id), or 0
    dirty,     \* the dirty set: rows mutated since the last sync point
    dur,       \* the last durable commit: [rows, nextId, stubHigh, dirty]
    rec,       \* rec[r]: the object a removed record answers for, or None
    kin,       \* kin[r]: the kernel's inode for nodeid r (this mount), or NoK
    nfs,       \* the NFS client's handles: [id, gen, obj]
    mints,     \* random generations drawn so far
    probe,     \* a probe by name in flight (ProbeByName), or NoProbe
    run,       \* "up", or "down" (stopped, crashed)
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
    cmpSplit   \* a listing's compare differed from BtAgree (history)

dbVars == <<rows, nextId, stubHigh, dirty>>
countVars == <<crashes, powers, wipes>>
netVars == <<sid, dbSid, srv, hep, swaps, outages>>
rootVars == <<rootBt, dbRootBt, dbRootOf>>
vars == <<bName, bState, rows, nextId, stubHigh, dirty, dur, rec, kin, nfs,
          mints, probe, run, clean, countVars, badMade, netVars, rootVars,
          cmpSplit>>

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

Durable == [rows |-> rows, nextId |-> nextId, stubHigh |-> stubHigh,
            dirty |-> dirty]

RowType == [ex : BOOLEAN, stub : BOOLEAN, obj : Objs \cup Names \cup {None},
            ino : Nat, hino : Nat, hgen : Nat, hep : Nat, gen : Nat, bt : Nat,
            fgen : Nat, name : Names \cup {None}, bobj : Objs \cup {None},
            tm : Objs \cup {None, Epoch}, tmEver : BOOLEAN]

TypeOK ==
    /\ bName \in [Names -> Objs \cup {None}]
    /\ bState \in [Objs -> {"unborn", "alive", "dead"}]
    /\ rows \in [AllIds -> RowType]
    /\ nextId \in Nat /\ stubHigh \in StubIds \cup {0}
    /\ dirty \subseteq Ids
    /\ rec \in [Ids -> Files \cup {None}]
    /\ kin \in [AllIds -> [held : BOOLEAN, gen : Nat,
                           obj : Objs \cup Names \cup {None}]]
    /\ nfs \subseteq [id : AllIds, gen : Nat, obj : Objs \cup Names]
    /\ mints \in 0..MaxMints
    /\ run \in {"up", "down"} /\ clean \in BOOLEAN
    /\ badMade \in BOOLEAN
    /\ sid \in {1, 2} /\ dbSid \in {0, 1, 2}
    /\ srv \in {"up", "down"} /\ hep \in Nat
    /\ swaps \in 0..MaxSwaps /\ outages \in 0..MaxOutages
    /\ rootBt \in Nat /\ dbRootBt \in Nat /\ dbRootOf \in Nat
    /\ cmpSplit \in BOOLEAN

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

\* What a request on nodeid r that reaches the backing filesystem resolves
\* to (OpenNode: open_by_handle_at, then VerifyBackingIdentity): the removed
\* record's object, the row's object if its handle reaches one that
\* matches the row, a stub's name (answered from its row), or ESTALE; EIO,
\* or with TransientEstale ESTALE, while the server is out (nothing
\* reached). Phase 14, without a row: the inode found by number (its plan:
\* "any request for an uncached nodeid resolves through 14.2").
Resolve(r) ==
    IF r \in Ids /\ rec[r] # None THEN rec[r]
    ELSE IF rows[r].ex /\ rows[r].stub THEN rows[r].obj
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
\* row: the generation of the inode found by number.
DotAnswer(r) ==
    IF rows[r].ex THEN rows[r].fgen
    ELSE IF Target /\ r \in Inos /\ Answering /\ ByIno(r) # None
         THEN HGen(ByIno(r))
    ELSE 0

\* The kernel accepts an NFS handle: it holds a matching inode, or dcfs's
\* LOOKUP(".") reply carries the handle's generation.
Accepts(h) ==
    \/ kin[h.id].held /\ kin[h.id].gen = h.gen
    \/ DotAnswer(h.id) = h.gen

\* An object (or a stub's name) still exists: alive, or a boundary at that
\* name.
Live(x) == IF x \in Names THEN bName[x] \in Boundaries ELSE bState[x] = "alive"

-----------------------------------------------------------------------------
(* Steps shared by the actions.                                            *)

\* An entry reply handing out nodeid r with generation g for x: the kernel
\* makes its inode (fuse_iget), keeps the one it has if the generation is
\* the same, and marks it bad if not.
Reply(r, g, x) ==
    /\ kin' = [kin EXCEPT ![r] = IF @.held /\ @.gen = g THEN @
                                 ELSE [held |-> TRUE, gen |-> g, obj |-> x]]
    /\ badMade' = (badMade \/ (kin[r].held /\ kin[r].gen # g))

\* An object nothing names and no removed record holds is freed. `bs` is
\* the step's own change of the objects' states.
Freed(bs) ==
    bState' = [o \in Objs |->
                 IF bs[o] = "alive" /\ ~(\E n \in Names : bName'[n] = o)
                    /\ ~(\E r \in Ids : rec'[r] = o)
                 THEN "dead" ELSE bs[o]]

\* The stub rows of name n (stubs is keyed by its parent and name).
StubOf(rs, n) == {s \in StubIds : rs[s].ex /\ rs[s].stub /\ rs[s].name = n}
WithoutStubOf(rs, n) ==
    [i \in AllIds |-> IF i \in StubOf(rs, n) THEN NoRow ELSE rs[i]]

FileRowIds(rs) == {r \in Ids : rs[r].ex /\ ~rs[r].stub}

\* cache::UpsertInode over rows rs, for an object seen as i (ghost x):
\* [rows, nextId, mints, id], and ok FALSE if a bound stops it.
Upsert(rs, i, x) ==
    IF Target
    THEN LET r == i.ino IN
         IF rs[r].ex /\ UpsertMatch(rs[r], i)
         THEN [ok |-> TRUE, rows |-> rs, nextId |-> nextId, mints |-> mints,
               id |-> r]
         ELSE [ok |-> TRUE, rows |-> [rs EXCEPT ![r] = FileRow(x, i, i.hgen)],
               nextId |-> nextId, mints |-> mints, id |-> r]
    ELSE LET m == {r \in FileRowIds(rs) : UpsertMatch(rs[r], i)}
             stale == {r \in FileRowIds(rs) : rs[r].ino = i.ino} \ m
             kept == [k \in AllIds |-> IF k \in stale THEN NoRow ELSE rs[k]]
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
                  nextId |-> nextId, mints |-> mints, id |-> e]
            ELSE [ok |-> r \in RowIds /\ (BugGenFromId \/ mints < MaxMints),
                  rows |-> IF r \in RowIds
                           THEN [kept EXCEPT ![r] = FileRow(x, i, g)]
                           ELSE kept,
                  nextId |-> Max({nextId, r + 1}),
                  mints |-> IF BugGenFromId THEN mints ELSE mints + 1,
                  id |-> r]

\* A resolve of name n that found x, seen as i: the stub of n goes (a
\* relisting finds it no boundary), its row is found or made, and its
\* nodeid handed out (LookupOrPopulate, ResolveName, EntryFor, ReplyEntry).
Record(n, i, x) ==
    LET u == Upsert(WithoutStubOf(rows, n), i, x) IN
    /\ u.ok
    /\ rows' = u.rows /\ nextId' = u.nextId /\ mints' = u.mints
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
    /\ Up /\ Idle /\ Answering /\ ~ProbeByName /\ bName[n] \in Files
    /\ \E i \in Seen(bName[n]) :
         /\ Record(n, i, bName[n])
         /\ cmpSplit' = (cmpSplit \/ \E r \in FileRowIds(rows) :
                                        rows[r].ino = i.ino
                                        /\ ListingSplit(rows[r], i))
    /\ UNCHANGED <<bName, bState, stubHigh, dirty, dur, rec, nfs, probe, run,
                   clean, countVars>>

\* Whether a boundary root's statx may report a time that is no time (a
\* nanosecond field of a second or more): FALSE here, overridden in
\* MC_ident_stubs_bad_time.cfg and the configurations built on it.
StubTimeMayBeBad == FALSE

\* Whether Refuse puts back the code before 78e79a6e0, which rewrote an
\* existing stub's times to the epoch at a root statx whose times are no
\* time: FALSE here, overridden (BugStubTimeEpoch <- MCTrue) only in
\* known_bugs/ident_stub_time_epoch.cfg. Not a member of BtimeBugs, which
\* names birth-time behaviours.
BugStubTimeEpoch == FALSE

\* LOOKUP of a refused name: its stub (cache::SetRefused): the same one if
\* the name has one, its birth time rewritten from the boundary's probe
\* (kSqlUpdateStubAttr), else the next nodeid up from the highest ever
\* handed out, with a fresh random generation. A root statx whose times
\* are no time (bad) leaves an existing stub's times as they were and
\* gives a new stub the epoch (russ, 2026-12-01, option (a) of row F1357;
\* BugStubTimeEpoch puts back the epoch it wrote before).
Refuse(n) ==
    /\ Up /\ Idle /\ Answering /\ bName[n] \in Boundaries
    /\ \E i \in Seen(bName[n]), bad \in IF StubTimeMayBeBad THEN BOOLEAN
                                                         ELSE {FALSE} :
       IF StubOf(rows, n) # {}
       THEN LET s == CHOOSE s \in StubOf(rows, n) : TRUE
                bt == Written(rows[s].bt, i, "stub_raw" \in BtimeBugs,
                              "stub_keep" \notin BtimeBugs)
                tm == IF ~bad THEN bName[n]
                      ELSE IF BugStubTimeEpoch THEN Epoch
                      ELSE rows[s].tm
            IN /\ Reply(s, rows[s].fgen, n)
               /\ rows' = [rows EXCEPT ![s].bt = bt,
                                        ![s].bobj = bName[n],
                                        ![s].tm = tm,
                                        ![s].tmEver = @ \/ ~bad]
               /\ UNCHANGED <<stubHigh, mints>>
       ELSE LET s == IF stubHigh = 0 THEN Min(StubIds) ELSE stubHigh + 1
                g == IF BugStubGenFixed THEN 1 ELSE mints + 1
                bt == Written(0, i, "stub_raw" \in BtimeBugs, TRUE)
            IN /\ s \in StubIds /\ (BugStubGenFixed \/ mints < MaxMints)
               /\ rows' = [rows EXCEPT
                             ![s] = [StubRow(n, g) EXCEPT
                                       !.bt = bt, !.bobj = bName[n],
                                       !.tm = IF bad THEN Epoch
                                              ELSE bName[n],
                                       !.tmEver = ~bad]]
               /\ stubHigh' = s
               /\ mints' = IF BugStubGenFixed THEN mints ELSE mints + 1
               /\ Reply(s, g, n)
    /\ UNCHANGED <<bName, bState, nextId, dirty, dur, rec, nfs, probe, run,
                   clean, countVars>>

\* CREATE (MKDIR, ...) of n: a new object, maybe on a recycled inode
\* number, probed and recorded (RecordNewChild).
Create(n) ==
    /\ Up /\ Idle /\ Answering /\ bName[n] = None
    /\ \E o \in Files \ SwapObjs :
         /\ bState[o] = "unborn"
         /\ ~\E x \in Files : bState[x] = "alive" /\ InoOf[x] = InoOf[o]
         /\ bName' = [bName EXCEPT ![n] = o]
         /\ bState' = [bState EXCEPT ![o] = "alive"]
         /\ \E i \in Seen(o) : Record(n, i, o)
    /\ UNCHANGED <<stubHigh, dirty, dur, rec, nfs, probe, run, clean,
                   countVars>>

\* UNLINK (RMDIR) of n: phase 1 marks its row dirty; the syscall; a removed
\* record holds the object if the kernel holds its nodeid (HoldForRemoval);
\* phase 3 deletes the row (the object has no link left).
Unlink(n) ==
    /\ Up /\ Idle /\ Answering /\ bName[n] \in Files
    /\ LET o == bName[n]
           R == RowsOf(o)
       IN /\ MarkDirty(R)
          /\ bName' = [bName EXCEPT ![n] = None]
          /\ rec' = [r \in Ids |-> IF r \in R /\ kin[r].held THEN o
                                   ELSE rec[r]]
          /\ rows' = [r \in AllIds |-> IF r \in R THEN NoRow ELSE rows[r]]
          /\ Freed(bState)
    /\ UNCHANGED <<nextId, stubHigh, kin, nfs, mints, probe, run, clean,
                   countVars, badMade>>

\* RENAME of n to a free name m: the object keeps its row and nodeid.
Rename(n, m) ==
    /\ Up /\ Idle /\ Answering /\ n # m /\ bName[n] \in Files
    /\ bName[m] = None
    /\ MarkDirty(RowsOf(bName[n]))
    /\ bName' = [bName EXCEPT ![m] = bName[n], ![n] = None]
    /\ rows' = WithoutStubOf(rows, m)
    /\ UNCHANGED <<bState, nextId, stubHigh, rec, kin, nfs, mints, probe, run,
                   clean, countVars, badMade>>

\* ESTALE the parent check confirms (StaleOrUnreadable asks the parent, by
\* name, whether the object is gone). Abstracted: the check gives an answer
\* only while the server answers; during an outage its lookups fail too, a
\* name that cannot be checked, and the row stays (14.10b's rule that a
\* parent's unconfirmed ESTALE is not "gone"; BugUnconfirmedEstale is
\* today's code at depth two).
Confirmed(r) == Resolve(r) = Estale /\ (Answering \/ BugUnconfirmedEstale)

\* A request on nodeid r that reaches the backing filesystem (a refresh, an
\* open, ParentOf) and resolves to a confirmed ESTALE: the row goes
\* (ForgetStale). A request that is served changes nothing here, nor does
\* one that fails during an outage (EIO, or an unconfirmed ESTALE:
\* StaleOrUnreadable keeps the row), unless BugForgetOnError.
Access(r) ==
    /\ Up /\ Idle
    /\ kin[r].held \/ \E h \in nfs : h.id = r
    /\ rows[r].ex /\ ~rows[r].stub
    /\ Confirmed(r) \/ (BugForgetOnError /\ Resolve(r) = Eio)
    /\ rows' = [rows EXCEPT ![r] = NoRow]
    /\ UNCHANGED <<bName, bState, nextId, stubHigh, dirty, dur, rec, kin, nfs,
                   mints, probe, run, clean, countVars, badMade>>

\* The NFS client presents handle h and the kernel holds no inode with its
\* generation: LOOKUP(h.id, "."). dcfs answers from the row (EntryFor;
\* Phase 14 without a row: by inode number, recording a row). The kernel
\* makes its inode either way (fuse_lookup_name) and then compares
\* generations.
DotLookup(h) ==
    /\ Up /\ Idle /\ h \in nfs
    /\ ~(kin[h.id].held /\ kin[h.id].gen = h.gen)
    /\ DotAnswer(h.id) # 0
    /\ IF rows[h.id].ex
       THEN /\ Reply(h.id, rows[h.id].fgen, rows[h.id].obj)
            /\ UNCHANGED rows
       ELSE LET x == ByIno(h.id) IN
            /\ \E i \in Seen(x) :
                 rows' = [rows EXCEPT ![h.id] = FileRow(x, i, HGen(x))]
            /\ Reply(h.id, HGen(x), x)
    /\ UNCHANGED <<bName, bState, nextId, stubHigh, dirty, dur, rec, nfs,
                   mints, probe, run, clean, countVars>>

\* A request on nodeid r that reaches its object through an
\* identity-verified descriptor and stats it (every WriteAttrs caller on a
\* file row: RefreshAttrs, RefreshAttrsFromFd, FillHeldAttrs,
\* RecordNewLink, ReconcileAttrs): cache::UpdateAttr writes the birth time
\* it saw. Not on a removed record's nodeid (its row is gone).
Refresh(r) ==
    /\ Up /\ Idle /\ Answering /\ rec[r] = None
    /\ kin[r].held \/ \E h \in nfs : h.id = r
    /\ rows[r].ex /\ ~rows[r].stub /\ Resolve(r) \in Files
    /\ \E i \in Seen(Resolve(r)) :
         rows' = [rows EXCEPT
                   ![r].bt = Written(rows[r].bt, i,
                                     "refresh_raw" \in BtimeBugs,
                                     "refresh_overwrite" \in BtimeBugs)]
    /\ UNCHANGED <<bName, bState, nextId, stubHigh, dirty, dur, rec, kin, nfs,
                   mints, probe, run, clean, countVars, badMade>>

\* LINK of the object a removed record holds (rec[r], still alive) to a
\* free name n (LinkRemoved, RecordRelinked, cache::ReinstateInode): its
\* row comes back with the nodeid's generation and the birth time a statx
\* of the held descriptor saw, and the removed record goes.
Relink(r, n) ==
    /\ Up /\ Idle /\ Answering /\ rec[r] # None /\ bState[rec[r]] = "alive"
    /\ ~rows[r].ex /\ bName[n] = None
    /\ \E i \in Seen(rec[r]) :
         rows' = [WithoutStubOf(rows, n) EXCEPT
                   ![r] = [FileRow(rec[r], i, kin[r].gen) EXCEPT
                             !.bt = Written(0, i,
                                            "reinstate_raw" \in BtimeBugs,
                                            TRUE)]]
    /\ bName' = [bName EXCEPT ![n] = rec[r]]
    /\ rec' = [rec EXCEPT ![r] = None]
    /\ MarkDirty({r})
    /\ UNCHANGED <<bState, nextId, stubHigh, kin, nfs, mints, probe, run,
                   clean, countVars, badMade>>

\* The NFS client gets a handle of an inode the kernel holds
\* (fuse_encode_fh: its nodeid and generation).
NfsTake(r) ==
    /\ Up /\ kin[r].held /\ Cardinality(nfs) < MaxHandles
    /\ nfs' = nfs \cup {[id |-> r, gen |-> kin[r].gen, obj |-> kin[r].obj]}
    /\ nfs' # nfs
    /\ UNCHANGED <<bName, bState, rows, nextId, stubHigh, dirty, dur, rec, kin,
                   mints, probe, run, clean, countVars, badMade>>

\* The kernel evicts its inode for r (the last FORGET): a removed record
\* for it goes.
Evict(r) ==
    /\ Up /\ kin[r].held
    /\ kin' = [kin EXCEPT ![r] = NoK]
    /\ rec' = IF r \in Ids THEN [rec EXCEPT ![r] = None] ELSE rec
    /\ UNCHANGED <<bName, rows, nextId, stubHigh, dirty, dur, nfs, mints,
                   probe, run, clean, countVars, badMade>>
    /\ Freed(bState)

\* A sync point empties the dirty set (ClearDirty, not durable by itself).
Sync ==
    /\ Up /\ Idle /\ dirty # {}
    /\ dirty' = {}
    /\ UNCHANGED <<bName, bState, rows, nextId, stubHigh, dur, rec, kin, nfs,
                   mints, probe, run, clean, countVars, badMade>>

\* A durable commit (a phase 1 elsewhere, the cache's durable point: an
\* fsync of its WAL, at a sync point or an FSYNC).
Persist ==
    /\ Up /\ Track /\ dur # Durable
    /\ dur' = Durable
    /\ UNCHANGED <<bName, bState, rows, nextId, stubHigh, dirty, rec, kin, nfs,
                   mints, probe, run, clean, countVars, badMade>>

-----------------------------------------------------------------------------
(* A probe by name (ProbeByName): the statx, then the handle and the       *)
(* generation in ProbeOrder, each read resolving the name again, with      *)
(* anything else between them. Not the code, which reads all of it through *)
(* one descriptor (Lookup).                                                *)

ProbeStat(n) ==
    /\ Up /\ Idle /\ Answering /\ ProbeByName /\ bName[n] \in Files
    /\ \E i \in Seen(bName[n]) :
         probe' = [NoProbe EXCEPT !.n = n, !.st = bName[n],
                                  !.ino = InoOf[bName[n]],
                                  !.bt = i.bt, !.raw = i.raw, !.step = 1]
    /\ UNCHANGED <<bName, bState, rows, nextId, stubHigh, dirty, dur, rec, kin,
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
               /\ UNCHANGED <<rows, nextId, mints, kin, badMade>>
          ELSE IF probe.step = 1
          THEN /\ probe' = [p EXCEPT !.step = 2]
               /\ UNCHANGED <<rows, nextId, mints, kin, badMade>>
          ELSE /\ probe' = NoProbe
               /\ Record(probe.n, [ino |-> p.ino, hino |-> p.hino,
                                   hgen |-> p.hgen, hep |-> hep,
                                   gen |-> p.gen, bt |-> p.bt,
                                   raw |-> p.raw], probe.st)
    /\ UNCHANGED <<bName, bState, stubHigh, dirty, dur, rec, nfs, run, clean,
                   countVars>>

-----------------------------------------------------------------------------
(* Changes behind dcfs's back (OutOfBand), while it runs or not.           *)

OobUnlink(n) ==
    /\ OutOfBand /\ bName[n] # None
    /\ bName' = [bName EXCEPT ![n] = None]
    /\ UNCHANGED <<rows, nextId, stubHigh, dirty, dur, rec, kin, nfs, mints,
                   probe, run, clean, countVars, badMade>>
    /\ Freed(bState)

\* A new object at n, maybe on a recycled inode number (or a filesystem
\* mounted there: a boundary).
OobCreate(n) ==
    /\ OutOfBand /\ bName[n] = None
    /\ \E o \in Objs \ SwapObjs :
         /\ bState[o] = "unborn"
         /\ o \in Files =>
              ~\E x \in Files : bState[x] = "alive" /\ InoOf[x] = InoOf[o]
         /\ bName' = [bName EXCEPT ![n] = o]
         /\ bState' = [bState EXCEPT ![o] = "alive"]
    /\ UNCHANGED <<rows, nextId, stubHigh, dirty, dur, rec, kin, nfs, mints,
                   probe, run, clean, countVars, badMade>>

OobRename(n, m) ==
    /\ OutOfBand /\ n # m /\ bName[n] # None /\ bName[m] = None
    /\ bName' = [bName EXCEPT ![m] = bName[n], ![n] = None]
    /\ UNCHANGED <<bState, rows, nextId, stubHigh, dirty, dur, rec, kin, nfs,
                   mints, probe, run, clean, countVars, badMade>>

-----------------------------------------------------------------------------
(* Runs.                                                                   *)

\* The kernel's mount goes (a new one holds no inode) and dcfs's memory
\* (removed records, a probe in flight) with it.
Reset ==
    /\ kin' = [r \in AllIds |-> NoK]
    /\ rec' = [r \in Ids |-> None]
    /\ probe' = NoProbe
    /\ run' = "down"

\* The daemon dies: the database keeps what it committed.
Crash ==
    /\ Up /\ crashes < MaxCrashes
    /\ Reset /\ clean' = FALSE /\ crashes' = crashes + 1
    /\ bName' = bName /\ Freed(bState)
    /\ UNCHANGED <<rows, nextId, stubHigh, dirty, dur, nfs, mints, powers,
                   wipes, badMade>>

\* A power loss: the database rolls back to its last durable commit.
PowerLoss ==
    /\ Up /\ powers < MaxPowerLosses
    /\ Reset /\ clean' = FALSE /\ powers' = powers + 1
    /\ rows' = dur.rows /\ nextId' = dur.nextId /\ stubHigh' = dur.stubHigh
    /\ dirty' = dur.dirty
    /\ bName' = bName /\ Freed(bState)
    /\ UNCHANGED <<dur, nfs, mints, crashes, wipes, badMade>>

\* DESTROY and FinishRun: the sync point, a checkpoint, the clean flag.
Stop ==
    /\ Up /\ Idle
    /\ Reset /\ clean' = TRUE /\ dirty' = {}
    /\ dur' = IF Track THEN [Durable EXCEPT !.dirty = {}] ELSE dur
    /\ bName' = bName /\ Freed(bState)
    /\ UNCHANGED <<rows, nextId, stubHigh, nfs, mints, countVars, badMade>>

\* The cache database is deleted while dcfs is stopped.
Wipe ==
    /\ run = "down" /\ wipes < MaxWipes
    /\ rows' = [r \in AllIds |-> NoRow] /\ nextId' = 1 /\ stubHigh' = 0
    /\ dirty' = {}
    /\ dur' = IF Track
              THEN [rows |-> [r \in AllIds |-> NoRow], nextId |-> 1,
                    stubHigh |-> 0, dirty |-> {}]
              ELSE dur
    /\ clean' = TRUE /\ wipes' = wipes + 1
    /\ dbSid' = 0 /\ dbRootBt' = 0 /\ dbRootOf' = 0
    /\ UNCHANGED <<bName, bState, rec, kin, nfs, mints, probe, run, crashes,
                   powers, badMade, sid, srv, hep, swaps, outages, rootBt,
                   cmpSplit>>

\* The start's check of the backing (main.cc after backing::ProbeRoot) with
\* root probe p: the identity the database recorded (or none), and the
\* root's birth time agrees with the root row's.
RootChecked(p) ==
    /\ dbSid \in {0, sid}
    /\ "root_no_btime" \in BtimeBugs \/ BtAgree(dbRootBt, p.bt)

\* The start (backing::Startup): the backing's identity is the one the
\* database recorded (or a new database records it), and the root row is
\* written from the root's probe (UpsertRoot); RecoverDirty empties
\* the dirty set, StartRun's commit is durable, and after an unclean
\* shutdown every row that was dirty is probed by handle
\* (ProbeRecoveredRows: OpenNode) and goes if that resolves to a confirmed
\* ESTALE (no removed record exists yet, so a live object is a named one: no nlink-0
\* case).
Start ==
    /\ run = "down"
    /\ \E p \in RootSeen :
         /\ BugNoSourceCheck \/ RootChecked(p)
         /\ dbRootBt' = Written(dbRootBt, p, "root_raw" \in BtimeBugs,
                                "root_overwrite" \in BtimeBugs)
    /\ dbRootOf' = rootBt
    /\ run' = "up" /\ clean' = FALSE /\ dbSid' = sid
    /\ dirty' = {}
    /\ dur' = IF Track THEN [Durable EXCEPT !.dirty = {}] ELSE dur
    /\ rows' = IF clean THEN rows
               ELSE [r \in AllIds |->
                       IF r \in dirty /\ rows[r].ex /\ ~rows[r].stub
                          /\ Confirmed(r)
                       THEN NoRow ELSE rows[r]]
    /\ UNCHANGED <<bName, bState, nextId, stubHigh, rec, kin, nfs, mints,
                   probe, countVars, badMade, sid, srv, hep, swaps, outages,
                   rootBt, cmpSplit>>

\* The start finds another backing's identity (main.cc: the database's
\* source identity, a UUID or for a network backing only f_type, then the
\* root row's handle, which is what tells two exports apart) and refuses;
\* the
\* administrator deletes the database, which is always safe, and starts
\* again with a cold cache. (Not a Wipe: no bound, since refusing is the
\* only way on.) The root's birth time, where the root row has one,
\* refuses as another identity does.
StartRefused ==
    /\ run = "down" /\ ~BugNoSourceCheck
    /\ \E p \in RootSeen :
         /\ ~RootChecked(p)
         /\ dbRootBt' = Written(0, p, "root_raw" \in BtimeBugs, TRUE)
    /\ dbRootOf' = rootBt
    /\ run' = "up" /\ clean' = FALSE /\ dbSid' = sid
    /\ rows' = [r \in AllIds |-> NoRow] /\ nextId' = 1 /\ stubHigh' = 0
    /\ dirty' = {}
    /\ dur' = IF Track
              THEN [rows |-> [r \in AllIds |-> NoRow], nextId |-> 1,
                    stubHigh |-> 0, dirty |-> {}]
              ELSE dur
    /\ UNCHANGED <<bName, bState, rec, kin, nfs, mints, probe, countVars,
                   badMade, sid, srv, hep, swaps, outages, rootBt, cmpSplit>>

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
\* dcfs). Between runs, or (SwapWhileUp) while dcfs runs.
Swap ==
    /\ swaps < MaxSwaps /\ SwapObjs # {}
    /\ ~Up \/ SwapWhileUp
    /\ bName' = SwapBName
    /\ bState' = [o \in Objs |->
                    IF o \in SwapObjs THEN "alive"
                    ELSE IF bState[o] = "alive" THEN "dead" ELSE bState[o]]
    /\ sid' = IF SameIdentity THEN sid ELSE 3 - sid
    /\ rootBt' = IF SwapRootBt = "other" /\ "btime" \in Evidence
                 THEN rootBt + 1 ELSE rootBt
    /\ swaps' = swaps + 1
    /\ UNCHANGED <<rows, nextId, stubHigh, dirty, dur, rec, kin, nfs, mints,
                   probe, run, clean, countVars, badMade, dbSid, srv, hep,
                   outages, dbRootBt, dbRootOf, cmpSplit>>

\* A server outage: requests that reach the backing get EIO (soft mount)
\* or wait (hard mount) until ServerUp; a server with volatile handles
\* comes back with new handle bytes for every object.
ServerDown ==
    /\ Answering /\ outages < MaxOutages
    /\ srv' = "down" /\ outages' = outages + 1
    /\ UNCHANGED <<bName, bState, rows, nextId, stubHigh, dirty, dur, rec, kin,
                   nfs, mints, probe, run, clean, countVars, badMade, sid,
                   dbSid, hep, swaps, rootVars, cmpSplit>>

ServerUp ==
    /\ ~Answering
    /\ srv' = "up"
    /\ hep' = IF VolatileHandles THEN hep + 1 ELSE hep
    /\ UNCHANGED <<bName, bState, rows, nextId, stubHigh, dirty, dur, rec, kin,
                   nfs, mints, probe, run, clean, countVars, badMade, sid,
                   dbSid, swaps, outages, rootVars, cmpSplit>>

\* A write of the root row's attributes (RefreshAttrs of
\* cache::kRootInode, a GETATTR of /: through OpenRoot, no
\* VerifyBackingIdentity), from the root's probe: cache::UpdateAttr, as
\* Refresh.
RefreshRoot ==
    /\ Up /\ Idle /\ Answering
    /\ \E p \in RootSeen :
         dbRootBt' = Written(dbRootBt, p, "refresh_raw" \in BtimeBugs,
                             "refresh_overwrite" \in BtimeBugs)
    /\ dbRootOf' = rootBt
    /\ UNCHANGED <<bName, bState, rows, nextId, stubHigh, dirty, dur, rec, kin,
                   nfs, mints, probe, run, clean, countVars, badMade, netVars,
                   rootBt, cmpSplit>>

-----------------------------------------------------------------------------

Init ==
    /\ bName = InitBName
    /\ bState = [o \in Objs |->
                   IF \E n \in Names : InitBName[n] = o
                   THEN "alive" ELSE "unborn"]
    /\ rows = [r \in AllIds |-> NoRow]
    /\ nextId = 1
    /\ stubHigh = 0
    /\ dirty = {}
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
    /\ rootBt = IF "btime" \in Evidence
                THEN Max({GenOf[o] : o \in Objs}) + 1 ELSE 0
    /\ dbRootBt = rootBt /\ dbRootOf = rootBt
    /\ cmpSplit = FALSE

\* The actions that leave the server, the backing's identity and the root
\* alone (netVars, rootVars), and those that do not.
Next ==
    \/ /\ \/ \E n \in Names : Refuse(n) \/ Create(n)
                              \/ Unlink(n) \/ ProbeStat(n) \/ OobUnlink(n)
                              \/ OobCreate(n)
          \/ \E n, m \in Names : Rename(n, m) \/ OobRename(n, m)
          \/ \E r \in AllIds : Access(r) \/ NfsTake(r) \/ Evict(r)
          \/ \E r \in Ids : Refresh(r)
          \/ \E r \in Ids, n \in Names : Relink(r, n)
          \/ \E h \in nfs : DotLookup(h)
          \/ ProbeRead \/ Sync \/ Persist
          \/ Crash \/ PowerLoss \/ Stop
       /\ UNCHANGED <<netVars, rootVars, cmpSplit>>
    \/ /\ \E n \in Names : Lookup(n)
       /\ UNCHANGED <<netVars, rootVars>>
    \/ Wipe \/ Start \/ StartRefused
    \/ Swap \/ ServerDown \/ ServerUp \/ RefreshRoot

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

\* (2) ESTALE exactly when gone or replaced: a handle of an object that
\* still exists is accepted and reaches it (once the server answers) ...
ServedWhileLive ==
    (Up /\ Idle /\ Answering) => \A h \in nfs : Live(h.obj) =>
                                   Accepts(h) /\ Resolve(h.id) = h.obj

\* ... and one of an object that is gone is not served (not for a stub
\* whose boundary went behind dcfs's back: answered from its row, until its
\* parent is listed again; docs/design.md "Boundary stubs").
GoneIsStale ==
    Up => \A h \in nfs :
            ~Live(h.obj) /\ ~(h.obj \in Names /\ OutOfBand)
              => ~Accepts(h) \/ Resolve(h.id) \in NotServed

\* (3) A row whose object is gone (its inode number maybe recycled)
\* resolves to ESTALE (EIO during an outage) at every entry point: a reopen
\* by handle (OpenNode, and through it ParentOf and the start's probe) and
\* a probe of a name (UpsertInode, which must not take it over for another
\* object).
ReuseDetected ==
    Up => \A r \in Ids :
            rows[r].ex /\ ~rows[r].stub /\ ~Live(rows[r].obj) =>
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
           rows[r].ex /\ ~rows[r].stub /\ rows'[r].ex
           /\ rows'[r].obj = rows[r].obj /\ KnownBt(rows[r].bt)
             => rows'[r].bt = rows[r].bt]_vars

\* ... a stub's birth time is unknown or its boundary's ...
StubBtimeIsItsBoundarys ==
    \A s \in StubIds : rows[s].ex => rows[s].bt \in {0, Btime(rows[s].bobj)}

\* ... a stub that has held a boundary's times never goes back to the
\* epoch (a root statx whose times are no time keeps them) ...
StubTimesNotOverwritten ==
    \A s \in StubIds : rows[s].ex /\ rows[s].tmEver => rows[s].tm # Epoch

\* ... and what it does not give (limitations/ident_stub_time_kept.cfg):
\* a stub's times are its boundary's or the epoch, which fails once
\* another filesystem is mounted at the name and its root's times are no
\* time ...
StubTimesAreItsBoundarys ==
    \A s \in StubIds : rows[s].ex => rows[s].tm \in {rows[s].bobj, Epoch}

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

=============================================================================
