\* SPDX-License-Identifier: MIT
-------------------------------- MODULE dcfs --------------------------------
(***************************************************************************)
(* A model of dcfs's write-through protocol (docs/design.md, "The          *)
(* write-through protocol", "Crashes, power loss and recovery",            *)
(* "Concurrency, today and with coroutines").                              *)
(*                                                                         *)
(* What is modelled: one cached directory D (the root) whose entries are   *)
(* the names in `Names`; the backing filesystem's view of D (name ->       *)
(* object, and D's own attributes, abstracted to a version stamp); the     *)
(* cache database's view of D (one dentry row per name, the completeness   *)
(* flag and its epoch, D's cached attributes, D's row in the dirty set,    *)
(* the clean-shutdown flag); for both disks, which of their states a crash *)
(* may leave (for the backing filesystem, the sequence of its states since *)
(* its last durable point, and a crash-consistency regime that says which  *)
(* states a power loss may make of it: step 12.8); and the daemon's        *)
(* in-memory state (fill guards, the durable part of the dirty set,        *)
(* requests in flight).                                                    *)
(*                                                                         *)
(* Requests run concurrently, interleaving at every backing syscall: the   *)
(* coroutine architecture the design prepares for. A request's code        *)
(* between two syscalls runs without interruption by other requests (as    *)
(* it does on one thread with synchronous SQLite), but a crash can happen  *)
(* between any two of its transactions.                                    *)
(*                                                                         *)
(* formal/README.md explains every variable and action, names the dcfs     *)
(* function each one stands for, and lists the abstractions.               *)
(*                                                                         *)
(* The Bug* constants re-introduce one historical bug each (see            *)
(* docs/plan/audits/ and formal/README.md); every real configuration sets  *)
(* them all FALSE. They exist so that formal/known_bugs/ can show the      *)
(* model is fine-grained enough to find those bugs.                        *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets, Sequences, TLC

CONSTANTS
    Names,          \* the names in D, e.g. {"a", "b"}
    Procs,          \* request slots: at most this many requests in flight
    Requests,       \* the request kinds the model issues (subset of AllKinds)
    MaxMutations,   \* bound: mutations started over a whole behavior
    MaxCrashes,     \* bound: crashes over a whole behavior
    KernelDirLock,  \* the kernel serializes D's namespace ops, lookups, readdirs
    Interrupts,     \* FUSE_INTERRUPT is modelled (Phase 22: Interrupt)
    \* The backing filesystem's crash consistency (step 12.8, Ferrite and
    \* DFSCQ; see "The backing filesystem's crash consistency" below):
    Reorder,        \* "seq", "metaprefix" or "ext4": which states a power
                    \* loss may leave of the writes since the last syncfs
    DirFsyncPersistsFiles,  \* an fsync of D also persists the data of the
                            \* files D names (FALSE: only D's own metadata)
    LongNames,      \* the names longer than the backing's f_namelen
                    \* (Context::name_max): never answered from the cache
    BugPhase1NotDurable,        \* crash F1
    BugCreateKeepsParentAttrs,  \* crash F3
    BugUnguardedFills,          \* tri-state F1
    BugRestoreComplete,         \* tri-state F4
    BugSyncIgnoresMutations,    \* finding sync_during_mutation (R4)
    BugReaddirplusUnlocked,     \* finding readdirplus_unlocked (R4)
    BugRenameStaleSource,       \* finding rename_stale_source (R4)
    \* Interrupts (Phase 22; none historical, known_bugs/interrupt_*):
    BugInterruptAfterSyscall,   \* interruptible after the backing syscall
    BugInterruptUndo,           \* an interrupt puts the resolved name back
    BugInterruptLeaksGuard      \* an interrupted mutation never Ends

AllKinds == {"lookup", "readdir", "readdirplus", "getattr",
             "create", "linkcreate", "unlink", "rename", "attrchange", "sync"}
\* The requests of a regular file F (step 23.8; "Access times of a file"
\* below). Not in AllKinds: the configurations that leave them out keep
\* F's state constant, and their state counts.
FileKinds == {"fopen", "frelease", "fgetattr", "fset", "fcreate", "flookup"}
\* (Step 23.11: "fcreate", the create of F under its name in D, and
\* "flookup", a lookup of that name: "Born-dirty create" below.)
\* The requests that touch a file's data or make it durable (step 12.8): a
\* write to the file a name holds, through a writable open (passthrough),
\* the kernel's FSYNC of it, and its FSYNCDIR of D (step 25.28b). No record
\* of D's changes at any; they exist so that the backing filesystem's crash
\* regimes have data to reorder and barriers to reorder it against (the
\* litmus configurations, MClitmus.tla). Not in AllKinds: the
\* configurations without them keep their state spaces.
DataKinds == {"write", "fsync", "fsyncdir"}
\* The requests that sync: the periodic sync point ("sync"), and the
\* kernel's FSYNC of a file and FSYNCDIR of D, each the backing filesystem's
\* fsync and the cache's durable point (step 25.28b: sync points that run no
\* syncfs).
SyncKinds == {"sync", "fsync", "fsyncdir"}
\* The guard events of D that the kernel does not exclude by D's lock
\* (EntriesKinds below; NotRefusedUnderTheLock): "drename", a rename of D
\* itself within its parent (cache::BeginRename marks D's attributes
\* unknown and is in flight on D; vfs_rename locks a moved directory only
\* when it changes parent), and "prune", the prune of the fill guards
\* (Touch of any other inode, at FillGuards::max_touched entries), which
\* raises the floor under every snapshot of D and F. Not in AllKinds: the
\* configurations without them keep their state spaces.
UnlockedDKinds == {"drename", "prune"}
Regimes == {"seq", "metaprefix", "ext4"}

ASSUME /\ LongNames \subseteq Names
       /\ Names # {} /\ IsFiniteSet(Names) /\ Names \cap {"F@D", "F#"} = {}
       /\ Procs # {} /\ IsFiniteSet(Procs)
       /\ Requests \subseteq AllKinds \cup FileKinds \cup DataKinds
                              \cup UnlockedDKinds
       /\ Reorder \in Regimes /\ DirFsyncPersistsFiles \in BOOLEAN
       /\ MaxMutations \in Nat /\ MaxCrashes \in Nat
       /\ \A b \in {KernelDirLock, Interrupts, BugPhase1NotDurable,
                    BugCreateKeepsParentAttrs, BugUnguardedFills,
                    BugRestoreComplete, BugSyncIgnoresMutations,
                    BugReaddirplusUnlocked, BugRenameStaleSource,
                    BugInterruptAfterSyscall, BugInterruptUndo,
                    BugInterruptLeaksGuard} :
              b \in BOOLEAN

-----------------------------------------------------------------------------
(* Values *)

NoObj   == "-"        \* backing: no object under this name
NoRow   == "none"     \* cache: no dentry row (read through `complete`)
Unknown == "unknown"  \* cache: dentry row in state 'unknown'
Absent  == "absent"   \* cache: dentry row in state 'absent' (negative entry)
None    == "_"        \* an unused name or label

NumNames == Cardinality(Names)
NameOrder == CHOOSE f \in [1..NumNames -> Names] :
                 \A i, j \in 1..NumNames : i # j => f[i] # f[j]
\* Backing objects are identities (inode number + generation): never reused.
\* Objects o1..oN can exist initially (one per name); every create makes the
\* next fresh one, o(N+1), o(N+2), ...
Obj(i) == "o" \o ToString(i)
InitObj(n) == Obj(CHOOSE i \in 1..NumNames : NameOrder[i] = n)
MaxStamp == NumNames + MaxMutations
Objs == {Obj(i) : i \in 1..MaxStamp}
\* A dentry row: present (the object), absent, unknown, or no row at all.
DentVals == Objs \cup {NoRow, Unknown, Absent}

(* A second directory E (P6-S7, the two-directory rename model; followups  *)
(* row F331): the names of `Names` in ENames are E's, the others D's        *)
(* (DNames). A rename may move an object between D and E (Cross); every    *)
(* other request names D's names only, but for a lookup, which may name   *)
(* E's. D and E are siblings in one parent (the root's), and the model     *)
(* keeps E's cache state as D's: its dentries are rows of `dent` under its *)
(* names, its attributes (`eattrValid`, `eattr`), its dirty row (`edirty`) *)
(* and its fill guards (`ge`) are their own. E's listing is never complete *)
(* and never populated: a lookup of one of its names resolves the name     *)
(* alone (backing::ResolveName). With ENames = {} (every configuration but *)
(* the two-directory ones) nothing of E changes and D is what it was.      *)
(* DirObjs are the objects that are directories: what a rename's types     *)
(* (ENOTDIR, EISDIR) and the `..` of a moved directory (DotDotFollows)     *)
(* read. A configuration overrides both (ENames <- ..., DirObjs <- ...).   *)
ENames == {}
DNames == Names \ ENames
DirObjs == {}
IsDir(o) == o \in DirObjs
\* The directory of name x, and whether rename (or request) r names E.
DirOf(x) == IF x \in ENames THEN "E" ELSE "D"
Cross(r) == {r.n, r.m} \cap ENames # {}

ASSUME /\ ENames \subseteq Names /\ ENames \cap LongNames = {}
       /\ DNames # {}

\* A state of the backing filesystem: D's entries, and D's attributes
\* (mtime/ctime/nlink), abstracted to the stamp of the last change to D;
\* F's attributes (its access time above all), the stamp of the last
\* change to F (a read through passthrough, a setattr, its create); `fs`,
\* the stamp of the last of those that was not a read (step 23.11, from
\* step 23.10: a ghost, so that F's cached attributes can be checked for
\* being behind as well as ahead, all but the access time); `fn`, whether
\* F exists, under its name in D (step 23.11: F may be created; a name
\* apart from Names, like 23.10's); and each named
\* object's data (its contents: 0 empty, else the stamp of the write that
\* wrote them, or the object's number for the contents an initial object
\* starts with; one block, written whole by each write: step 12.8).
\* (P6-S7: `ever`, E's attributes, as `ver` is D's.)
BStates == [names : [Names -> Objs \cup {NoObj}], ver : 0..MaxStamp,
            ever : 0..MaxStamp,
            f : 0..MaxStamp, fs : 0..MaxStamp, fn : BOOLEAN,
            data : [Objs -> 0..MaxStamp]]
\* The contents objects start with: an initial object (o1..oN) has some
\* (its number), a created one none. Only the write requests change them.
InitData == [o \in Objs |-> IF \E i \in 1..NumNames : o = Obj(i)
                            THEN CHOOSE i \in 1..NumNames : o = Obj(i)
                            ELSE 0]
\* The metadata of a backing state: D's entries and attributes, and F's
\* attributes (what the cache's records describe; a crash state of the
\* metadata, MetaCrash, is one of these).
Meta(b) == [names |-> b.names, ver |-> b.ver, ever |-> b.ever, f |-> b.f,
            fs |-> b.fs, fn |-> b.fn]
\* D's part of it (what Observed reads): its entries, F's name with them
\* (and E's entries and attributes).
DMeta(m) == [names |-> m.names, ver |-> m.ver, ever |-> m.ever, fn |-> m.fn]
\* A cached dentry of F's name in D: present, absent, or unknown (no row).
FDentVals == {"present", "absent", "unknown"}
\* F's row in the `dirty` table: none, atime_only = 1, or a mutation's.
FDirtyVals == {"no", "atime", "mut"}
\* A state of the cache database, as far as D (and F) is concerned.
DBStates == [dent : [Names -> DentVals],  \* dentries rows (parent = D)
             complete : BOOLEAN,          \* directories.children_complete
             epoch : Nat,                 \* directories.epoch
             attrValid : BOOLEAN,         \* inodes.attrs_valid of D
             attr : 0..MaxStamp,          \* D's cached attributes (0 while
                                          \* unknown: the stale hint the code
                                          \* keeps is never served)
             dirty : BOOLEAN,             \* D is in the `dirty` table
             clean : BOOLEAN,             \* cache_state.clean_shutdown
             fRow : BOOLEAN,              \* F has a row in `inodes` (23.11)
             fDent : FDentVals,           \* F's dentry in D (23.11)
             fValid : BOOLEAN,            \* F's inodes.attrs_valid
             fAttr : 0..MaxStamp,         \* F's cached attributes (0 while
                                          \* unknown)
             fDirty : FDirtyVals,         \* F's `dirty` row: none, or its
                                          \* atime_only reason
             eattrValid : BOOLEAN,        \* E's inodes.attrs_valid (P6-S7)
             eattr : 0..MaxStamp,         \* E's cached attributes
             edirty : BOOLEAN]            \* E is in the `dirty` table

\* What a request answered: an entry (found/neg), a listing, attributes.
NoRes == [k |-> "none", name |-> None, o |-> NoObj, s |-> {}, v |-> 0]

(* What a request replies (the reply ghost, step 12.7b): an errno class    *)
(* and the answers the reply carries, a set of answers as above (a         *)
(* lookup's entry or negative entry; a listing; D's attributes; a          *)
(* readdirplus carries a listing and D's attributes; a mutation, a sync    *)
(* or an error carries none), and the kind of the request that replied     *)
(* (`k`, set by Reply). The classes are the errnos the model's             *)
(* requests reply: "ok" (a negative entry is a successful reply),          *)
(* "ENOENT", "EEXIST", "EAGAIN", "EINTR" and "EREFUSED", a rename's        *)
(* syscall's every other error (RenameCanRefuse: ENOTEMPTY, EACCES, EXDEV, *)
(* ...), which the model does not tell apart. Every other errno of every   *)
(* other request is one the model never replies; a trace with one is cut   *)
(* there (README, "Trace validation").                                     *)
Errnos == {"ok", "ENOENT", "EEXIST", "EAGAIN", "EINTR", "EREFUSED",
           "ENOTDIR", "EISDIR"}
Rep(e, a) == [e |-> e, a |-> a, k |-> None]
NoRep == Rep(None, {})

Modes == {"up", "down", "recover", "start", "probe",
          "stop_sync", "stop_clear", "stop_ckpt", "stop_flag"}

-----------------------------------------------------------------------------
VARIABLES
    bCur,        \* the backing filesystem as the kernel sees it now
    bSeq,        \* the backing filesystem's states since its last durable
                 \* point, in order: bSeq[1] is durable, the last is bCur
                 \* (step 12.8; which states a power loss may leave of them
                 \* is the regime's: BCrash)
    dbCur,       \* the cache database as the daemon sees it now
    dbOpts,      \* database states a crash may leave: the last fsynced
                 \* commit and every later commit (a prefix of the WAL).
                 \* Read it only universally (\A s \in dbOpts, or a choice
                 \* among all of them): MC_large/MC_nolock leave
                 \* CacheDurable out on that ground (MC.tla).
    mode,        \* the daemon: "up" serving, "down", or a start/stop step
    seq,         \* FillGuards::seq (D is the only inode tracked: README)
    inflight,    \* FillGuards::inflight[D]
    eseq,        \* the clock of D's entries: advanced by the phase 1 and the
                 \* end of each mutation that changes them (see EntriesKinds)
    durableD,    \* D \in Context::dirty.durable
    running,     \* the request running code between two syscalls, or None
    ps,          \* per request slot: what it is doing (see IdleProc)
    servedWrong, \* history: some answer served from the cache was wrong
    fm,          \* F in the daemon's memory and the kernel (see NoF)
    stamp,       \* next fresh object / attribute stamp (history)
    muts,        \* mutations started so far (for the MaxMutations bound)
    crashes,     \* crashes so far (for the MaxCrashes bound)
    ge           \* E's FillGuards::touched[E], inflight[E], and E in
                 \* Context::dirty.durable (P6-S7; NoE)

vars == <<bCur, bSeq, dbCur, dbOpts, mode, seq, inflight, eseq, durableD,
          running, ps, servedWrong, fm, stamp, muts, crashes, ge>>

\* E in the daemon's memory: its guard's clock (touched[E]: every guard
\* event of E is a cross-directory rename's phase 1 or End, so the clock
\* counts those, as `seq` counts D's), the mutations in flight on it, and
\* whether it is durably dirty since the last sync point.
NoE == [seq |-> 0, inflight |-> 0, durable |-> FALSE]

\* F (step 23.8): `opens`, the kernel's open files of F (only through one
\* can it read F); `held`, dcfs's opens of F (BackingFile::refs: dcfs holds
\* F's backing descriptor while it is above 0; the kernel's RELEASE comes
\* once its file is gone, so `opens` drops first); `seq`/`inflight`,
\* FillGuards::touched[F] and inflight[F]; `durable`, F in
\* Context::dirty.durable; `expired`, F's atime-only row is older than the
\* kernel's dirtytime expiry (Context::dirty.atime_since and atime_expiry:
\* it drives a sync point then); `lost`, history: a power loss left F's cached
\* attributes behind the backing filesystem's (README: "Access times of a
\* file"), until the next record of them.
NoF == [opens |-> 0, held |-> 0, seq |-> 0, inflight |-> 0,
         durable |-> FALSE, lost |-> FALSE, expired |-> FALSE]

\* A request slot's local state. `pc` is where its code is; `locked` whether
\* it holds the kernel's lock on D; `lk`/`cont` are the name and the
\* continuation of a LookupOrPopulate in progress, `res` its answer; `snap`/
\* `esnap` a fill's FillSnapshot and D's epoch at that time (`snap`: also a
\* sync point's BeginSync snapshot); `rd*` what a
\* syscall read; `mseq` the seq of the mutation's phase 1 (Mutation::Owns);
\* `src` and `dst` a rename's resolved source and destination, `fl` its
\* flags (RenameFlags), `rsnap` D's entries clock when a rename or unlink
\* arrived (ResolveSnapshot); `attempts` whether a readdir
\* populated (1); `was` the pre-phase-1
\* completeness (BugRestoreComplete only). Fields are reset once used, so
\* that slots doing the same thing are the same state.
\*
\* For ReplyObservable (step 12.7b; ghosts, which no step of the code
\* reads): `eff` what the backing filesystem answered at the request's
\* effect point, its mutation's syscall ("ok", "EEXIST", "ENOENT"; None
\* before it); `win` the answers the backing gave to the request's queries
\* (BAns) at earlier instants since its call, that it no longer gives
\* (Remember); and, on an idle slot, `rep` the reply of the last request
\* that held it, and `rb`, flipped at every reply. A readdirplus also keeps
\* the listing it replies in `res` across its statx.
\*
\* Step 22.5: `intr`, whether the request's FUSE_INTERRUPT has arrived
\* (InterruptArrives), and `nsys`, a ghost: how many backing syscalls the
\* request has taken since (InterruptBound).
IdleProc == [pc |-> "idle", kind |-> None, n |-> None, m |-> None,
             locked |-> FALSE, lk |-> None, cont |-> None, res |-> NoRes,
             snap |-> 0, esnap |-> 0, rdObj |-> NoObj,
             rdList |-> [x \in Names |-> NoObj], rdVer |-> 0,
             mseq |-> 0, src |-> NoObj, dst |-> NoObj, fl |-> "none",
             rsnap |-> 0, attempts |-> 0,
             was |-> FALSE, eff |-> None, win |-> {}, rep |-> NoRep,
             rb |-> FALSE, fsnap |-> 0, fheld |-> FALSE, frel |-> 0,
             fdirty |-> FALSE, rdLink |-> FALSE, intr |-> FALSE,
             nsys |-> 0, emseq |-> 0, snapE |-> 0]

TypeOK ==
    /\ bCur \in BStates /\ bSeq \in Seq(BStates) /\ bSeq # <<>>
    /\ bSeq[Len(bSeq)] = bCur
    /\ dbCur \in DBStates /\ dbOpts \subseteq DBStates /\ dbCur \in dbOpts
    /\ mode \in Modes
    /\ seq \in Nat /\ inflight \in Nat /\ eseq \in Nat /\ durableD \in BOOLEAN
    /\ running \in Procs \cup {None}
    /\ \A p \in Procs : ps[p].locked \in BOOLEAN
    /\ Cardinality({p \in Procs : ps[p].locked}) <= 1
    /\ \A p \in Procs : /\ ps[p].eff \in Errnos \cup {None}
                       /\ ps[p].rep.e \in Errnos \cup {None}
                       /\ ps[p].intr \in BOOLEAN /\ ps[p].nsys \in Nat
    /\ servedWrong \in BOOLEAN
    /\ fm \in [opens : Nat, held : Nat, seq : Nat, inflight : Nat,
              durable : BOOLEAN, lost : BOOLEAN, expired : BOOLEAN]
    /\ fm.opens <= fm.held
    /\ stamp \in 1..(MaxStamp + 1) /\ muts \in 0..MaxMutations
    /\ crashes \in 0..MaxCrashes
    /\ ge \in [seq : Nat, inflight : Nat, durable : BOOLEAN]

-----------------------------------------------------------------------------
(* Reading the cache: cache::Lookup's three-way answer. *)

\* A name with no row is absent if the listing is complete, else unknown.
\* (D's listing: E's is never complete, P6-S7.)
ReadState(d, n) ==
    IF d.dent[n] = NoRow
    THEN (IF d.complete /\ n \notin ENames THEN Absent ELSE Unknown)
    ELSE d.dent[n]

\* cache::IsDirComplete: complete, and no row is unknown.
DirListable(d) == d.complete /\ \A x \in DNames : d.dent[x] # Unknown

\* cache::ListDir: the present rows.
Listing(d) == {x \in DNames : d.dent[x] \in Objs}

FoundOrNeg(n, o) ==
    IF o = NoObj THEN [NoRes EXCEPT !.k = "neg", !.name = n]
    ELSE [NoRes EXCEPT !.k = "found", !.name = n, !.o = o]
ListRes(s) == [NoRes EXCEPT !.k = "list", !.s = s]
AttrRes(v) == [NoRes EXCEPT !.k = "attr", !.v = v]

\* Whether answer r agrees with backing state b.
AnswerOK(r, b) ==
    CASE r.k = "found" -> b.names[r.name] = r.o
      [] r.k = "neg"   -> b.names[r.name] = NoObj
      [] r.k = "list"  -> r.s = {x \in DNames : b.names[x] # NoObj}
      [] r.k = "attr"  -> r.v = b.ver
      [] OTHER         -> TRUE

\* The names backing state b has in D.
BListing(b) == {x \in DNames : b.names[x] # NoObj}

\* The answers backing state b gives to the queries a request (slot state
\* r) can still reply an answer to: a lookup's name; an unlink's or a
\* rename's (source) name until its phase 1 or syscall (its reply is then
\* the syscall's, or EINTR), and a RENAME_EXCHANGE's destination too (its
\* ENOENT if that is missing); D's attributes for a getattr; the listing
\* for a readdir; both for a readdirplus. None for a create or a sync,
\* which reply no answer.
BAns(r, b) ==
    CASE r.kind = "lookup" -> {FoundOrNeg(r.n, b.names[r.n])}
      [] r.kind \in {"unlink", "rename"} /\ r.mseq = 0 /\ r.eff = None ->
           {FoundOrNeg(r.n, b.names[r.n])}
             \cup (IF r.fl = "exchange" THEN {FoundOrNeg(r.m, b.names[r.m])}
                   ELSE {})
      [] r.kind = "getattr" -> {AttrRes(b.ver)}
      [] r.kind = "readdir" -> {ListRes(BListing(b))}
      [] r.kind = "readdirplus" -> {ListRes(BListing(b)), AttrRes(b.ver)}
      [] OTHER -> {}

(* Writing: a commit appends to the WAL. A kSync commit (phase 1, startup,  *)
(* shutdown) fsyncs it, so every earlier commit is durable too; a normal    *)
(* commit may or may not survive a power loss.                              *)
(* That holds only while no fsync of the WAL has failed: after one, Linux   *)
(* returns 0 to later fsyncs while the pages it could not write may never   *)
(* reach the disk, and SQLite's recovery stops at the gap, so no later      *)
(* commit is durable (docs/design.md, "The cache's durable point";          *)
(* durability.tla's `failed`). Not modelled here: step 25.28d's model work  *)
(* covers it (a failed durable point ends the run, the cache discarded).    *)
Commit(new, sync) ==
    /\ dbCur' = new
    /\ dbOpts' = IF sync THEN {new} ELSE dbOpts \cup {new}

(***************************************************************************)
(* The backing filesystem's crash consistency (step 12.8; Ferrite:         *)
(* Bornholt et al., "Specifying and checking file system crash-consistency *)
(* models", ASPLOS 2016; DFSCQ: Chen et al., SOSP 2017). `bSeq` holds the  *)
(* backing states since the last durable point in the order the syscalls   *)
(* made them (DFSCQ's tree sequence): bSeq[1] is durable, each later one   *)
(* is one syscall's change more. A power loss leaves a state made of them  *)
(* (BCrash), and which ones is the regime, `Reorder`:                      *)
(*                                                                         *)
(*   "seq"         sequential crash consistency (Ferrite's SCC): one of    *)
(*                 them, i.e. a prefix of the writes, in order;            *)
(*   "metaprefix"  DFSCQ's metadata-prefix: the metadata (D's entries and  *)
(*                 attributes, F's attributes) as in one of them, and each *)
(*                 named file's data any *)
(*                 value it had in them (DFSCQ applies a data write to     *)
(*                 every tree, so data and metadata reorder freely);       *)
(*   "ext4"        an over-approximation of Ferrite's ext4 model (its     *)
(*                 Definition 7, data=ordered), which keeps two writes in  *)
(*                 program order only if (1) both change the same file's   *)
(*                 metadata, (2) both write the same block of a file, (3)  *)
(*                 both change the directory at an overlapping name, or    *)
(*                 (4) a write precedes an extend of the same file. D's    *)
(*                 entries follow (3) exactly (a create or an unlink of n  *)
(*                 touches {n}, a rename of n over m {n, m}); a file's     *)
(*                 data, one block, follows (2) and (4); D's attributes    *)
(*                 may come from any state of the sequence, more than the  *)
(*                 definition allows (a create can persist without its own *)
(*                 mtime change), and so may F's attributes (by (1) F's    *)
(*                 setattrs and access times persist in order, against    *)
(*                 nothing else). Anything else may persist in either      *)
(*                 order: changes of different names of D, D's attributes *)
(*                 against its entries, data against entries.              *)
(*                                                                         *)
(* A completed barrier makes what it orders durable: syncfs everything     *)
(* (Syncfs, what every sync point of dcfs runs); an fsync less (FsyncOnly, *)
(* what the kernel's FSYNC and FSYNCDIR pass through, step 25.28b).        *)
(***************************************************************************)

\* A backing syscall that changes D or a file's data: durable only after a
\* later syncfs; until then it is one more state in the sequence.
BWrite(new) == bCur' = new /\ bSeq' = Append(bSeq, new)

\* The names the change from bSeq[i-1] to bSeq[i] touched.
\* (Step 23.11: and F's name in D, "F@D", and F's attributes, "F#", as
\* items of their own: Items.)
Touched(i) ==
    {x \in Names : bSeq[i].names[x] # bSeq[i-1].names[x]}
    \cup (IF bSeq[i].fn # bSeq[i-1].fn THEN {"F@D"} ELSE {})
    \cup (IF bSeq[i].f # bSeq[i-1].f \/ bSeq[i].fs # bSeq[i-1].fs
          THEN {"F#"} ELSE {})
Items == Names \cup {"F@D", "F#"}

\* "metaprefix" and "ext4": the data of each file a power loss may leave,
\* any value it had in the sequence (only the files whose data changed
\* choose).
DataOpts(o) == {bSeq[i].data[o] : i \in 1..Len(bSeq)}
DataMoved == {o \in Objs : DataOpts(o) # {bCur.data[o]}}
DataCrash ==
    {[o \in Objs |-> IF o \in DataMoved THEN g[o] ELSE bCur.data[o]] :
       g \in {g \in [DataMoved -> 0..MaxStamp] :
                \A o \in DataMoved : g[o] \in DataOpts(o)}}

\* "ext4": D's entries a power loss may leave. Each name x keeps its changes
\* up to some point, pos[x], the last kept change of x (1: none), because
\* rule (3) orders every change of x after the earlier ones; a change that
\* touches two names (a rename) is kept for both or for neither. Then x
\* holds what it held after its last kept change: every change it depends
\* on (the earlier changes of the names it touched) is kept too.
\* (Step 23.11, from step 23.10: each item's points are chosen among its
\* own changes, PosOpts, item by item, so that TLC enumerates only those:
\* the same set as all functions from the items to 1..Len(bSeq) restricted
\* to them, which it would enumerate whole. F's attributes persist in order
\* by rule (1) and F's name by rule (3); its create changes both, so it is
\* kept for both or for neither. Before step 23.11 F had no name, and its
\* attributes came from any state of the sequence.)
PosOpts(x) == {1} \cup {i \in 2..Len(bSeq) : x \in Touched(i)}
RECURSIVE Choices(_)
Choices(S) ==
    IF S = {} THEN {[x \in {} |-> 1]}
    ELSE LET x == CHOOSE y \in S : TRUE
         IN {[y \in S |-> IF y = x THEN i ELSE g[y]] :
               i \in PosOpts(x), g \in Choices(S \ {x})}
NamePos == {pos \in Choices(Items) :
              \A i \in 2..Len(bSeq) : \A x, y \in Touched(i) :
                (i <= pos[x]) = (i <= pos[y])}

\* The states of the metadata a power loss may leave ("ext4": D's entries,
\* F's name and F's attributes as rules (1) and (3) allow, D's attributes
\* (and E's, P6-S7, each on its own) as in any state of the sequence;
\* otherwise all as in one state of the sequence).
EverOpts == IF ENames = {} THEN {1} ELSE 1..Len(bSeq)
MetaCrash ==
    IF Reorder = "ext4"
    THEN {[names |-> [x \in Names |-> bSeq[pos[x]].names[x]],
           ver |-> bSeq[k].ver, ever |-> bSeq[k2].ever,
           f |-> bSeq[pos["F#"]].f, fs |-> bSeq[pos["F#"]].fs,
           fn |-> bSeq[pos["F@D"]].fn] :
            pos \in NamePos, k \in 1..Len(bSeq), k2 \in EverOpts}
    ELSE {Meta(bSeq[k]) : k \in 1..Len(bSeq)}

\* The backing states a power loss may leave.
BCrash ==
    IF Reorder = "seq" THEN {bSeq[k] : k \in 1..Len(bSeq)}
    ELSE {[names |-> t.names, ver |-> t.ver, ever |-> t.ever, f |-> t.f,
           fs |-> t.fs, fn |-> t.fn, data |-> d] :
            t \in MetaCrash, d \in DataCrash}

\* syncfs(2): everything written is durable.
Syncfs == <<bCur>>

\* The sequence without repeated states (a barrier below can make two
\* neighbours equal; a crash may leave the same states either way).
Squash(s) ==
    LET keep == {i \in 1..Len(s) : i = 1 \/ s[i] # s[i - 1]}
        nth(j) == CHOOSE i \in keep : Cardinality({k \in keep : k <= i}) = j
    IN [j \in 1..Cardinality(keep) |-> s[nth(j)]]

\* A completed barrier that makes durable D's metadata (if `meta`), F's
\* attributes (if `fmeta`) and the data of the files `objs`: every state
\* of the sequence takes them from bCur, so a power loss leaves them as
\* they are now. Under "seq" a completed barrier makes durable everything
\* before it (the writes persist in order, so a crash that keeps it keeps
\* them all).
Force(meta, fmeta, objs) ==
    IF Reorder = "seq" THEN <<bCur>>
    ELSE Squash([i \in 1..Len(bSeq) |->
                  [names |-> IF meta THEN bCur.names ELSE bSeq[i].names,
                   ver |-> IF meta THEN bCur.ver ELSE bSeq[i].ver,
                   ever |-> IF meta THEN bCur.ever ELSE bSeq[i].ever,
                   f |-> IF fmeta THEN bCur.f ELSE bSeq[i].f,
                   fs |-> IF fmeta THEN bCur.fs ELSE bSeq[i].fs,
                   fn |-> IF meta THEN bCur.fn ELSE bSeq[i].fn,
                   data |-> [o \in Objs |-> IF o \in objs THEN bCur.data[o]
                                            ELSE bSeq[i].data[o]]]])

\* The files D names now.
NamedObjs == {bCur.names[x] : x \in DNames} \ {NoObj}

\* The fsync that the kernel's FSYNC or FSYNCDIR asked for, which dcfs
\* passes through (step 25.28b; FsyncFrom): what it makes durable, nothing
\* more. An fsync of D (an FSYNCDIR's; every kind but "fsync" takes this
\* branch, the periodic sync point too where a configuration makes this its
\* barrier) makes durable D's metadata (DFSCQ: an fsync of a directory
\* flushes all pending metadata; Ferrite: every update of D is ordered
\* before it) and, with DirFsyncPersistsFiles, the data of the files D
\* names (and under "metaprefix" all metadata, F's attributes too). An
\* fsync of a file ("fsync") makes durable its data, and under
\* "metaprefix" all metadata too (DFSCQ's fsync ends the tree sequence);
\* under "ext4" not D's entry for it (Definition 7 orders before an fsync
\* of f only the updates of f, and creating f is an update of D).
FsyncOnly(r) ==
    LET all == Reorder = "metaprefix" IN
    IF r.kind = "fsync"
    THEN Force(all, all,
               IF bCur.names[r.n] = NoObj THEN {} ELSE {bCur.names[r.n]})
    ELSE Force(TRUE, all, IF DirFsyncPersistsFiles THEN NamedObjs ELSE {})

\* The barrier of sync point r's request, before it clears the dirty set:
\* syncfs (backing::SyncBacking).
SyncBarrier(r) == Syncfs

\* The backing filesystem changes from bCur to b2: request r remembers the
\* answers its queries had until now and no longer have (ReplyObservable:
\* the answers its reply may carry are those, and the ones they have now).
Remember(r, b2) == [r EXCEPT !.win = r.win \cup (BAns(r, bCur) \ BAns(r, b2))]

(* The fill guard (cache::CanFill) and mutation ownership                    *)
(* (cache::Mutation::Owns), for D. Every phase 1 and every end of a         *)
(* mutation touches D here (every modelled mutation names D), so            *)
(* FillGuards::touched[D] is always `seq` and "touched[D] <= snapshot" is   *)
(* "seq <= snapshot".                                                       *)
CanFill(s) == BugUnguardedFills \/ (inflight = 0 /\ seq <= s)
Owns(r) == inflight = 1 /\ seq = r.mseq
\* E's (P6-S7): its own touched[E] and inflight[E], `ge`; a request's
\* snapshot of E's clock, and a rename's `emseq`, are its own too.
CanFillE(s) == BugUnguardedFills \/ (ge.inflight = 0 /\ ge.seq <= s)
CanFillAt(n, s) == IF n \in ENames THEN CanFillE(s) ELSE CanFill(s)
OwnsE(r) == ge.inflight = 1 /\ ge.seq = r.emseq

(* D's entries: what a name of D holds changes only by a mutation that     *)
(* changes D's entries, one of EntriesKinds (cache::MarkUnknown of D: its  *)
(* BeginCreate, BeginRemove, BeginRename and BeginLink). `eseq` is their   *)
(* clock, as `seq` is every guard event's; an attribute change of D, a      *)
(* rename of D itself in its parent ("drename") and a prune of the guards  *)
(* ("prune") move `seq` and not `eseq`. With KernelDirLock the kernel     *)
(* holds D's lock across each of EntriesKinds, so none of them begins or   *)
(* ends while an unlink or a rename of D resolves its names: what it       *)
(* resolved is what the names hold at its phase 1 (NotRefusedUnderTheLock). *)
EntriesKinds == {"create", "linkcreate", "unlink", "rename", "fcreate"}
EntriesInFlight ==
    \E q \in Procs : ps[q].mseq # 0 /\ ps[q].kind \in EntriesKinds
\* What an unlink or a rename records at its arrival (`rsnap`), and its
\* phase 1's test of it (U1, R1): no change of D's entries began or ended
\* since, and none is in flight. The code has no such test: it relies on the
\* kernel's lock, under which the test always holds (NotRefusedUnderTheLock);
\* the model keeps it for the configurations without the lock, a dcfs that
\* would need it, where it stops what rename_stale_source would make of an
\* overlap. known_bugs/phase1_reads_every_guard_event overrides both with
\* the old test, of every guard event of D.
ResolveSnapshot == eseq
Phase1Verifies(r) == ~EntriesInFlight /\ eseq <= r.rsnap
\* Not the code: the test of every guard event of D, as CanFill's.
GuardSnapshot == seq
Phase1VerifiesGuards(r) == inflight = 0 /\ seq <= r.rsnap

-----------------------------------------------------------------------------
(* Request steps. A step runs only while no other request is between two  *)
(* syscalls (`running`): a step that ends just before a syscall releases   *)
(* it, a step followed directly by more code keeps it. Syscall steps touch *)
(* only the backing filesystem and the slot's own state, and commute with  *)
(* every other request's code, so letting them wait for `running` too     *)
(* loses no behavior. (Two of them, ResolveProbe and PopulateRead, also    *)
(* take the fill snapshot the code takes just before the syscall, at the   *)
(* start of a stretch of code; between other requests' stretches is where  *)
(* that happens.)                                                          *)
(*                                                                         *)
(* Each step is written as XFrom(p, r): what slot p does with local state *)
(* r. X(p) applies it to the slot's current state; Arrive applies the     *)
(* first step of a request to a fresh one. The frame conditions for       *)
(* `mode`, `muts` and `crashes` are left to those callers.                *)

Free(p) == running \in {None, p}

\* The interruption points (the Interrupt section below): the pcs whose step
\* comes right after a CheckInterrupted in the code. D's: a lookup's probe
\* or population (a readdir's too), between the population's probe
\* batches, a mutation's syscall, a getattr's refresh; F's (step 22.5): its
\* create's, setattr's and write's syscall, its getattr's held fill or
\* refresh. Not a readdirplus's refresh of "." (RDP_stat): a listing
\* builds its first entry whatever comes, as the kernel's getdents does.
InterruptPcs == {"RN_probe", "PD_read", "PD_commit", "C_sys", "U_sys", "R_sys",
                 "A_sys", "GA_stat", "FC_sys", "FS_sys", "W_sys", "FG_stat",
                 "FG_rstat"}
\* Whether the interruption points see request r's interrupt: once it has
\* arrived (Interrupts::Interrupted). known_bugs/interrupt_ignored
\* overrides it.
Sees(r) == r.intr
\* The step from slot p's pc may run: unless it is an interruption point
\* that sees the request's interrupt, where Interrupt(p) is the only step
\* (step 22.5).
Proceeds(p) == ~(ps[p].pc \in InterruptPcs /\ Sees(ps[p]))

At(p, label) == ps[p].pc = label /\ Free(p) /\ mode = "up" /\ Proceeds(p)

\* The idle slot after request r (in slot state old) replied v: it keeps
\* the reply with r's kind (`rep`) and flips `rb`, so that a reply is
\* always a step that changes the state (ReplyObservable checks it).
\* (MC_liveness.cfg, which checks no reply property and has no VIEW to
\* merge idle slots, turns the reply ghost off with ForgetReply;
\* MC_interrupt_liveness.cfg keeps of it only whether the reply was EINTR,
\* which InterruptActedOn reads, with RecordEintr.)
RecordReply(old, r, v) ==
    [IdleProc EXCEPT !.rep = [v EXCEPT !.k = r.kind], !.rb = ~old.rb]
ForgetReply(old, r, v) == IdleProc
RecordEintr(old, r, v) ==
    IF v.e = "EINTR" THEN [IdleProc EXCEPT !.rep = Rep("EINTR", {})]
    ELSE IdleProc
\* Request r (slot p's state, or the request arriving in it) replies v and
\* is done (releasing the kernel's lock if held).
Reply(p, r, v) ==
    /\ ps' = [ps EXCEPT ![p] = RecordReply(ps[p], r, v)]
    /\ running' = None

\* What a failed mutation replies, after re-resolving its names: the error
\* its syscall returned. (known_bugs/reply_after_failed_syscall overrides
\* it with FailedReplyOK.)
FailedReply(r) == Rep(r.eff, {})
\* Not the code: a failed mutation that replies success.
FailedReplyOK(r) == Rep("ok", {})

\* The reply at the end of a LookupOrPopulate whose continuation is the
\* reply: a lookup's answer, or a failed mutation's error.
ReplyAt(r) == IF r.kind = "lookup" THEN Rep("ok", {r.res}) ELSE FailedReply(r)

\* More code follows directly (or the reply, if r.pc = "Reply").
Then(p, r) ==
    IF r.pc = "Reply" THEN Reply(p, r, ReplyAt(r))
    ELSE ps' = [ps EXCEPT ![p] = r] /\ running' = p
\* A syscall follows.
Syscall(p, r) == ps' = [ps EXCEPT ![p] = r] /\ running' = None
\* The slot after a backing syscall step: one more since its interrupt
\* arrived, if it has (InterruptBound counts them). Every step that is a
\* backing syscall of the slot's goes through AfterSyscall or MutSyscall;
\* the three that are a request's first step (S1From's syncfs, FLookupFrom's
\* probe, FsyncFrom's fsync) come before any arrival can (InterruptArrives).
Counted(r) == IF r.intr THEN [r EXCEPT !.nsys = @ + 1] ELSE r
\* This step was a syscall.
AfterSyscall(p, r) == ps' = [ps EXCEPT ![p] = Counted(r)] /\ UNCHANGED running
\* This step was a mutation's syscall, which changed D to b2; every other
\* request in flight remembers what its queries answered before.
MutSyscall(p, r, b2) ==
    /\ BWrite(b2)
    /\ ps' = [q \in Procs |-> IF q = p THEN Counted(r)
                             ELSE Remember(ps[q], b2)]
    /\ UNCHANGED running

\* Serving answer r from the cache: record whether it was wrong.
Serve(r) == servedWrong' = (servedWrong \/ ~AnswerOK(r, bCur))
NoServe == UNCHANGED servedWrong

UnchangedBacking == UNCHANGED <<bCur, bSeq>>
UnchangedDB == UNCHANGED <<dbCur, dbOpts>>
UnchangedGuards == UNCHANGED <<seq, inflight, eseq, durableD, ge, fm>>

(***************************************************************************)
(* backing::LookupOrPopulate(D, r.lk), then continue at r.cont with the   *)
(* answer in `res`.                                                       *)
(***************************************************************************)

\* The cache lookup. A known answer is served from the cache; an unknown
\* name is resolved alone (backing::ResolveName) if the listing is
\* complete, else the directory is listed (backing::PopulateDirectory).
\* A name in LongNames (longer than the backing's f_namelen) is not looked
\* up in the cache at all: it is resolved alone whatever the listing, and
\* nothing is populated (the backing may answer ENAMETOOLONG, which records
\* nothing; RNCommit's record of Absent is an ENOENT answer).
\* Both begin with OpenNode(D), a syscall.
\* (P6-S7: a name of E, whose listing is never complete and never
\* populated, is resolved alone.)
LKFrom(p, r) ==
    /\ LET n == r.lk
           v == dbCur.dent[n]
           ans == FoundOrNeg(n, IF v \in Objs THEN v ELSE NoObj)
       IN IF n \notin LongNames /\ ReadState(dbCur, n) # Unknown
          THEN /\ Serve(ans)
               /\ Then(p, [r EXCEPT !.pc = r.cont, !.res = ans,
                                    !.lk = None, !.cont = None])
          ELSE /\ NoServe
               /\ Syscall(p, [r EXCEPT !.pc = IF dbCur.complete
                                                \/ n \in LongNames
                                                \/ n \in ENames
                                               THEN "RN_probe"
                                               ELSE "PD_read"])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards
    /\ UNCHANGED stamp

\* ResolveName: the fill snapshot (cache::BeginFill, after OpenNode), and
\* the probe of the name (openat(D, name, O_PATH), statx, ...). (The
\* snapshot of E's guard clock for a name of E.)
RNProbe(p) ==
    /\ At(p, "RN_probe")
    /\ AfterSyscall(p, [ps[p] EXCEPT !.pc = "RN_commit",
                                     !.snap = IF ps[p].lk \in ENames
                                              THEN ge.seq ELSE seq,
                                     !.rdObj = bCur.names[ps[p].lk]])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>

\* ResolveName: record the name (present or absent) if CanFill(D), and
\* answer from what the probe read either way.
RNCommit(p) ==
    /\ At(p, "RN_commit")
    /\ LET r == ps[p]
           n == r.lk
           o == r.rdObj
       IN /\ IF CanFillAt(n, r.snap)
             THEN Commit([dbCur EXCEPT !.dent[n] = IF o = NoObj THEN Absent
                                                   ELSE o], FALSE)
             ELSE UnchangedDB
          /\ Then(p, [r EXCEPT !.pc = r.cont, !.res = FoundOrNeg(n, o),
                               !.lk = None, !.cont = None, !.snap = 0,
                               !.rdObj = NoObj])
    /\ UnchangedBacking /\ UnchangedGuards /\ UNCHANGED <<servedWrong, stamp>>

\* PopulateDirectory: the fill snapshot and D's epoch (after OpenNode),
\* and phase A: getdents64 and a probe of every child (D's: no name of E).
PDRead(p) ==
    /\ At(p, "PD_read")
    /\ AfterSyscall(p, [ps[p] EXCEPT !.pc = "PD_commit", !.snap = seq,
                                     !.esnap = dbCur.epoch,
                                     !.rdList = [x \in Names |->
                                                  IF x \in ENames THEN NoObj
                                                  ELSE bCur.names[x]]])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>

\* What LookupOrPopulate answers for name n when its population could not
\* be recorded: what the listing l read. (known_bugs/
\* reply_unknown_as_negative overrides it with UnknownAsNegative.)
UnrecordedAnswer(n, l) == FoundOrNeg(n, l[n])
\* Not the code: the cache's answer instead, an unknown name taken for a
\* negative one.
UnknownAsNegative(n, l) ==
    FoundOrNeg(n, IF dbCur.dent[n] \in Objs THEN dbCur.dent[n] ELSE NoObj)

\* PopulateDirectory phase B: if CanFill(D) and the epoch did not move,
\* link every listed child, prune every other row (PruneDentriesNotIn) and
\* mark D complete, in one transaction. Then LookupOrPopulate answers from
\* the cache if the listing was recorded, else from the listing itself;
\* readdir (ListCached) checks again or retries. Its interruption point
\* stands for the code's checks between the population's probe batches
\* only: the code's other ones, before its first read and each getdents64,
\* are PD_read's.
PDCommit(p) ==
    /\ At(p, "PD_commit")
    /\ LET r == ps[p]
           l == r.rdList
           ok == CanFill(r.snap) /\ dbCur.epoch = r.esnap
           new == [dbCur EXCEPT !.dent = [x \in Names |->
                                            IF x \in ENames THEN dbCur.dent[x]
                                            ELSE IF l[x] # NoObj THEN l[x]
                                            ELSE NoRow],
                                !.complete = TRUE]
           n == r.lk
           cached == FoundOrNeg(n, IF new.dent[n] \in Objs THEN new.dent[n]
                                   ELSE NoObj)
           r2 == [r EXCEPT !.snap = 0, !.esnap = 0,
                           !.rdList = [x \in Names |-> NoObj]]
       IN /\ IF ok THEN Commit(new, FALSE) ELSE UnchangedDB
          /\ IF r.kind \in {"readdir", "readdirplus"}
             THEN NoServe /\ Then(p, [r2 EXCEPT !.pc = "RD"])
             ELSE IF ok
             THEN /\ Serve(cached)
                  /\ Then(p, [r2 EXCEPT !.pc = r.cont, !.res = cached,
                                        !.lk = None, !.cont = None])
             ELSE /\ NoServe
                  /\ Then(p, [r2 EXCEPT !.pc = r.cont,
                                        !.res = UnrecordedAnswer(n, l),
                                        !.lk = None, !.cont = None])
    /\ UnchangedBacking /\ UnchangedGuards /\ UNCHANGED stamp

LK(p) == At(p, "LK") /\ LKFrom(p, ps[p])

(***************************************************************************)
(* Readdir and Readdirplus (DirCacheFS::ListCached, then "." and "..").   *)
(***************************************************************************)

\* ListCached: if the listing can be served (IsDirComplete), it is taken
\* from the cache (ListDir: the present rows) at once, before any syscall,
\* and that is the answer. Readdir then needs no syscall (ParentOf of the
\* root needs none); Readdirplus replies "." with EntryFor(D), which
\* refreshes D's attributes (BeginFill, then syscalls) if they are unknown.
\* Otherwise populate once (`attempts` 1) and check again; still not
\* listable, EAGAIN. BugReaddirplusUnlocked: Readdirplus lists only after
\* "."'s refresh, without checking again (finding readdirplus_unlocked).
RDFromCode(p, r) ==
    /\ IF DirListable(dbCur)
       THEN LET list == ListRes(Listing(dbCur)) IN
            IF r.kind = "readdir" \/ dbCur.attrValid
            THEN /\ Serve(list)
                 /\ Reply(p, r, Rep("ok", IF r.kind = "readdir" THEN {list}
                                       ELSE {list, AttrRes(dbCur.attr)}))
            ELSE /\ IF BugReaddirplusUnlocked THEN NoServe ELSE Serve(list)
                 /\ Syscall(p, [r EXCEPT !.pc = "RDP_stat", !.snap = seq,
                                         !.res = IF BugReaddirplusUnlocked
                                                 THEN NoRes ELSE list])
       ELSE /\ NoServe
            /\ IF r.attempts = 0
               THEN Syscall(p, [r EXCEPT !.pc = "PD_read", !.attempts = 1])
               ELSE Reply(p, r, Rep("EAGAIN", {}))
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards /\ UNCHANGED stamp

\* (Split so that limitations/atime_limits.tla can put a stamp of D's access
\* time around it: RDFrom <- RDFromStampingAtime.)
RDFrom(p, r) == RDFromCode(p, r)

RD(p) == At(p, "RD") /\ RDFrom(p, ps[p])

\* Readdirplus: FillAttrs(D), and the reply (the listing taken before the
\* refresh). BugReaddirplusUnlocked: ListDir now, without checking
\* IsDirComplete again.
RDPFill(p) ==
    /\ At(p, "RDP_fill")
    /\ IF CanFill(ps[p].snap)
       THEN Commit([dbCur EXCEPT !.attrValid = TRUE, !.attr = ps[p].rdVer],
                   FALSE)
       ELSE UnchangedDB
    /\ IF BugReaddirplusUnlocked THEN Serve(ListRes(Listing(dbCur)))
       ELSE NoServe
    /\ Reply(p, ps[p], Rep("ok", {IF BugReaddirplusUnlocked
                           THEN ListRes(Listing(dbCur)) ELSE ps[p].res,
                           AttrRes(ps[p].rdVer)}))
    /\ UnchangedBacking /\ UnchangedGuards /\ UNCHANGED stamp

(***************************************************************************)
(* Getattr of D (DirCacheFS::Getattr -> EntryFor -> FreshAttr), and the   *)
(* refreshes of D's attributes that end every mutation.                    *)
(***************************************************************************)

\* Valid attributes are served from the cache; otherwise RefreshAttrs:
\* BeginFill, then OpenNode and statx.
GAFrom(p, r) ==
    /\ IF dbCur.attrValid
       THEN Serve(AttrRes(dbCur.attr))
            /\ Reply(p, r, Rep("ok", {AttrRes(dbCur.attr)}))
       ELSE NoServe /\ Syscall(p, [r EXCEPT !.pc = "GA_stat", !.snap = seq])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards /\ UNCHANGED stamp

\* A statx of D (the label says for which request step).
Stat(p, label, next) ==
    /\ At(p, label)
    /\ AfterSyscall(p, [ps[p] EXCEPT !.pc = next, !.rdVer = bCur.ver])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>

\* backing::FillAttrs(D) with the slot's snapshot, then the reply (for a
\* getattr: what the statx read, not served from the cache; for a
\* mutation: success).
FillAttrsAndReply(p, label) ==
    /\ At(p, label)
    /\ IF CanFill(ps[p].snap)
       THEN Commit([dbCur EXCEPT !.attrValid = TRUE, !.attr = ps[p].rdVer],
                   FALSE)
       ELSE UnchangedDB
    /\ Reply(p, ps[p], IF ps[p].kind = "getattr"
                THEN Rep("ok", {AttrRes(ps[p].rdVer)}) ELSE Rep("ok", {}))
    /\ UnchangedBacking /\ UnchangedGuards /\ UNCHANGED <<servedWrong, stamp>>

(***************************************************************************)
(* Mutations: phase 1 (cache::BeginMutation and the Begin* functions).    *)
(***************************************************************************)

\* The "mark unknown" writes: each named row unknown, and (if `attrs`) D's
\* attributes unknown; D into the dirty set. BugRestoreComplete restores the
\* pre-per-name-state encoding: the row deleted and the listing marked
\* incomplete (MarkIncomplete bumps the epoch).
MarkUnknown(d, names, attrs) ==
    LET d1 == [d EXCEPT !.dent = [x \in Names |->
                                    IF x \in names
                                    THEN IF BugRestoreComplete THEN NoRow
                                         ELSE Unknown
                                    ELSE d.dent[x]],
                        !.attrValid = IF attrs THEN FALSE ELSE d.attrValid,
                        !.attr = IF attrs THEN 0 ELSE d.attr,
                        !.dirty = TRUE]
    IN IF BugRestoreComplete
       THEN [d1 EXCEPT !.complete = FALSE, !.epoch = d.epoch + 1]
       ELSE d1

\* Not the code (known_bugs/effect_before_syscall): a phase 1 that records
\* a removal's outcome (the names absent) before its syscall, instead of
\* marking them unknown. A configuration puts it in with MarkUnknown <-
\* MarkAbsentEarly.
MarkAbsentEarly(d, names, attrs) ==
    [d EXCEPT !.dent = [x \in Names |-> IF x \in names THEN Absent
                                       ELSE d.dent[x]],
              !.attrValid = IF attrs THEN FALSE ELSE d.attrValid,
              !.attr = IF attrs THEN 0 ELSE d.attr,
              !.dirty = TRUE]

\* One transaction, committed durably (kSync: a WAL fsync) unless D is
\* already durably dirty since the last sync point (the fast path, which
\* commits at normal durability). Then the mutation is in flight on D
\* (RegisterMutation). The caller records mseq = seq + 1. A mutation that
\* names names of D changes D's entries (`eseq`); one that names none (an
\* attribute change, a rename of D itself) does not. BeginWith takes phase
\* 1's writes as given: `new` is the cache after them.
\* P6-S7: a rename that names a name of E (cache::BeginRename of D and E)
\* touches E too, and commits at normal durability only if E is durably
\* dirty as well (Phase1Known: every id it marks is in
\* Context::dirty.durable; known_bugs/rename_cross_fast_path overrides it
\* with Phase1KnownD, D's alone).
Phase1Known(e) == durableD /\ (~e \/ ge.durable)
Phase1KnownD(e) == durableD
BeginWith(new, names) ==
    LET e == names \cap ENames # {}
        sync == ~Phase1Known(e) /\ ~BugPhase1NotDurable
    IN /\ Commit(new, sync)
       /\ durableD' = (durableD \/ sync)
       /\ seq' = seq + 1
       /\ inflight' = inflight + 1
       /\ eseq' = IF names # {} THEN eseq + 1 ELSE eseq
       /\ ge' = IF e THEN [seq |-> ge.seq + 1, inflight |-> ge.inflight + 1,
                           durable |-> ge.durable \/ sync]
                ELSE ge
       /\ UNCHANGED fm
BeginMutation(names, attrs) ==
    BeginWith(MarkUnknown(dbCur, names, attrs), names)

\* Mutation::End: no longer in flight. `entries`: the mutation changes D's
\* entries.
EndMutation(entries) ==
    /\ seq' = seq + 1 /\ inflight' = inflight - 1
    /\ eseq' = IF entries THEN eseq + 1 ELSE eseq
    /\ UNCHANGED <<durableD, ge, fm>>
\* Mutation::End of F's own mutation (a setattr of F, FSetFrom: after its
\* syscall, or at its interruption point).
FEndMutation == /\ fm' = [fm EXCEPT !.seq = @ + 1, !.inflight = @ - 1]
                /\ UNCHANGED <<seq, inflight, eseq, durableD, ge>>
\* Mutation::End of request r's mutation, which may be in flight on E too
\* (`emseq`, P6-S7): E is touched and released as D is.
EndMutationOf(r, entries) ==
    /\ seq' = seq + 1 /\ inflight' = inflight - 1
    /\ eseq' = IF entries THEN eseq + 1 ELSE eseq
    /\ ge' = IF r.emseq # 0
             THEN [ge EXCEPT !.seq = @ + 1, !.inflight = @ - 1] ELSE ge
    /\ UNCHANGED <<durableD, fm>>

\* BugRestoreComplete: the old phase 3's "MarkDirComplete(parent, true) if it
\* was complete before phase 1", applied to `d`.
Restore(r, d) ==
    IF BugRestoreComplete /\ r.was THEN [d EXCEPT !.complete = TRUE] ELSE d

\* The slot after phase 1 (and E's clock after it, for a rename across D
\* and E: `emseq`).
InFlight(r, next) ==
    [r EXCEPT !.pc = next, !.mseq = seq + 1, !.res = NoRes,
              !.emseq = IF Cross(r) THEN ge.seq + 1 ELSE 0,
              !.was = BugRestoreComplete /\ dbCur.complete]

(* Create (DirCacheFS::CreateChild; Mknod, Mkdir, Symlink, Create), and   *)
(* "linkcreate": the link of an unnamed O_TMPFILE file into D (step 23.4; *)
(* DirCacheFS::Link of a file Tmpfile made). To D the second is a create  *)
(* too: a new object appears under a name that did not exist; the only    *)
(* difference is that the code knows which object, so its phase 3 needs  *)
(* no probe (backing::RecordNewLink links the name to the file's row).    *)

\* Phase 1 (cache::BeginCreate): the name unknown, D's attributes unknown
\* (not with BugCreateKeepsParentAttrs), D dirty. Then OpenNode(D) and the
\* create syscall.
C1From(p, r) ==
    /\ BeginMutation({r.n}, ~BugCreateKeepsParentAttrs)
    /\ Syscall(p, InFlight(r, "C_sys"))
    /\ UnchangedBacking /\ UNCHANGED <<servedWrong, stamp>>

\* Phase 2: mkdirat/openat(O_CREAT)/... (or a linkcreate's linkat): EEXIST
\* if the name exists. A linkcreate's object is the unnamed file, new to D
\* (a fresh identity), and its phase 3 is next, knowing it.
CSys(p) ==
    /\ At(p, "C_sys")
    /\ LET n == ps[p].n IN
       IF bCur.names[n] = NoObj
       THEN /\ stamp' = stamp + 1
            /\ MutSyscall(p,
                   IF ps[p].kind = "linkcreate"
                   THEN [ps[p] EXCEPT !.pc = "C_rec", !.rdObj = Obj(stamp),
                                      !.eff = "ok"]
                   ELSE [ps[p] EXCEPT !.pc = "C_probe", !.eff = "ok"],
                   [bCur EXCEPT !.names = [@ EXCEPT ![n] = Obj(stamp)],
                               !.ver = stamp])
       ELSE /\ UNCHANGED <<bCur, bSeq, stamp>>
            /\ AfterSyscall(p, [ps[p] EXCEPT !.pc = "C_fail",
                                             !.eff = "EEXIST"])
    /\ UnchangedDB /\ UnchangedGuards /\ UNCHANGED servedWrong

\* Phase 3, backing::RecordNewChild: probe the new name.
CProbe(p) ==
    /\ At(p, "C_probe")
    /\ AfterSyscall(p, [ps[p] EXCEPT !.pc = "C_rec",
                                     !.rdObj = bCur.names[ps[p].n]])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>

\* Phase 3: record the dentry if the mutation still Owns(D), in one
\* transaction; then Mutation::End; then RefreshAttrsFromFd(D) as a fill
\* (BeginFill, statx). A probe that found nothing (the name vanished)
\* fails RecordNewChild: End, and the error is replied.
CRec(p) ==
    /\ At(p, "C_rec")
    /\ LET r == ps[p]
           n == r.n
           o == r.rdObj
       IN IF o = NoObj
          THEN UnchangedDB /\ EndMutation(TRUE)
               /\ Reply(p, r, Rep("ENOENT", {}))
          ELSE /\ Commit(Restore(r, IF Owns(r)
                                    THEN [dbCur EXCEPT !.dent[n] = o]
                                    ELSE dbCur), FALSE)
               /\ EndMutation(TRUE)
               /\ Syscall(p, [r EXCEPT !.pc = "C_stat", !.snap = seq + 1,
                                       !.mseq = 0, !.rdObj = NoObj,
                                       !.was = FALSE])
    /\ UnchangedBacking /\ UNCHANGED <<servedWrong, stamp>>

\* A failed phase 2: Mutation::End, then ReresolveAfterFailure (a
\* LookupOrPopulate of the name); the syscall's error is replied.
Fail(p, label, name, cont) ==
    /\ At(p, label)
    /\ EndMutationOf(ps[p], TRUE)
    /\ Then(p, [ps[p] EXCEPT !.pc = "LK", !.lk = name, !.cont = cont,
                             !.mseq = 0, !.emseq = 0, !.was = FALSE])
    /\ UnchangedBacking /\ UnchangedDB /\ UNCHANGED <<servedWrong, stamp>>

(* A change of D's own attributes (step 12.11): DirCacheFS::Setattr,      *)
(* Setxattr and Removexattr (an xattr change changes D's ctime), and the   *)
(* flag-setting Ioctl (FS_IOC_SETFLAGS, FS_IOC_FSSETXATTR) of D. Phase 1   *)
(* marks D's attributes unknown and D dirty; the syscall changes them;     *)
(* Mutation::End, with no record of its own ("phase 3 is refreshes        *)
(* only"); then a refresh, as a fill. The model's attribute change never  *)
(* fails (a trace with a failed one is cut there).                         *)

\* Phase 1 (cache::BeginAttrChange, BeginXattrChange): D's attributes
\* unknown, D dirty. Then the interruption point and the syscall.
A1From(p, r) ==
    /\ BeginMutation({}, TRUE)
    /\ Syscall(p, InFlight(r, "A_sys"))
    /\ UnchangedBacking /\ UNCHANGED <<servedWrong, stamp>>

\* Phase 2: chmod/utimensat/setxattr/ioctl...: D's attributes change.
ASys(p) ==
    /\ At(p, "A_sys")
    /\ stamp' = stamp + 1
    /\ MutSyscall(p, [ps[p] EXCEPT !.pc = "A3", !.eff = "ok"],
                   [bCur EXCEPT !.ver = stamp])
    /\ UnchangedDB /\ UnchangedGuards /\ UNCHANGED servedWrong

\* The end of an attribute change: Mutation::End (known_bugs/
\* attr_change_end_skipped overrides it with AttrChangeEndSkipped).
AttrChangeEnd == EndMutation(FALSE)
\* Not the code: an attribute change that never Ends (8.2's mutation
\* survivors: a deleted Mutation::End after copy_file_range, fallocate,
\* setattr), its guard left raised.
AttrChangeEndSkipped == UNCHANGED <<seq, inflight, eseq, durableD, ge, fm>>

\* Mutation::End, then the refresh (RefreshAttrs, RefreshAttrsFromFd): its
\* fill snapshot, taken right after the End, then OpenNode and statx.
A3(p) ==
    /\ At(p, "A3")
    /\ AttrChangeEnd
    /\ Syscall(p, [ps[p] EXCEPT !.pc = "A_stat", !.snap = seq', !.mseq = 0])
    /\ UnchangedBacking /\ UnchangedDB /\ UNCHANGED <<servedWrong, stamp>>

(* Unlink and Rmdir (DirCacheFS::RemoveChild). *)

\* After resolving the name: ENOENT, or phase 1 (cache::BeginRemove: the
\* name and D's attributes unknown, D dirty), then the unlinkat syscall.
\* The code's phase 1 cannot refuse: with the kernel's lock no change of
\* D's entries overlaps the resolve (Phase1Verifies, NotRefusedUnderTheLock).
\* Without the lock, where Phase1Verifies fails, Phase1Refusal: the request
\* writes nothing, waits at `wait` (U_wait, R_wait) until no change of D's
\* entries is in flight, and resolves again (Retry), without bound
\* (docs/design.md, "waiting or ... retrying without bound"). The code has
\* no such path, relying on the lock: it is what a multi-threaded dcfs must
\* implement, by a retry or a wait that blocks the overlapping change. The
\* wait gives up the daemon's one thread (`running`), else the change it
\* waits for could never end. known_bugs/rename_reply_eagain and
\* unlink_reply_eagain override it with ReplyEagain, the model before
\* P6-S1: EAGAIN, which docs/design.md forbids.
WaitToRetry(p, r, wait) ==
    /\ ps' = [ps EXCEPT ![p] = [r EXCEPT !.pc = wait]]
    /\ running' = None
Phase1Refusal(p, r, wait) == WaitToRetry(p, r, wait)
ReplyEagain(p, r, wait) == Reply(p, r, Rep("EAGAIN", {}))
\* The snapshot of D's entries a request takes when it resolves again.
\* known_bugs/rename_no_retry_progress overrides it with
\* StaleRetrySnapshot, which keeps the one it took at its arrival.
RetrySnapshot(r) == ResolveSnapshot
StaleRetrySnapshot(r) == r.rsnap
\* The wait's end: once no change of D's entries is in flight, resolve the
\* first name again (continuing at `cont`), with a fresh snapshot. The
\* request keeps its `win`: its answers are still the backing's since its
\* call.
Retry(p, label, cont) ==
    /\ At(p, label) /\ ~EntriesInFlight
    /\ Then(p, [ps[p] EXCEPT !.pc = "LK", !.lk = ps[p].n, !.cont = cont,
                             !.res = NoRes, !.src = NoObj, !.dst = NoObj,
                             !.rsnap = RetrySnapshot(ps[p])])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>
U1(p) ==
    /\ At(p, "U1")
    /\ LET r == ps[p] IN
       IF r.res.k = "neg"
       THEN /\ Reply(p, r, Rep("ENOENT", {r.res}))
            /\ UnchangedDB /\ UnchangedGuards
       ELSE IF Phase1Verifies(r)
       THEN /\ BeginMutation({r.n}, TRUE)
            /\ Syscall(p, [InFlight(r, "U_sys") EXCEPT !.rsnap = 0])
       ELSE /\ UnchangedDB /\ UnchangedGuards
            /\ Phase1Refusal(p, r, "U_wait")
    /\ UnchangedBacking /\ UNCHANGED <<servedWrong, stamp>>

\* Phase 2: unlinkat(D, name): ENOENT if the name is gone.
USys(p) ==
    /\ At(p, "U_sys")
    /\ LET n == ps[p].n IN
       IF bCur.names[n] # NoObj
       THEN /\ stamp' = stamp + 1
            /\ MutSyscall(p, [ps[p] EXCEPT !.pc = "U3", !.eff = "ok"],
                           [bCur EXCEPT !.names = [@ EXCEPT ![n] = NoObj],
                                       !.ver = stamp])
       ELSE /\ UNCHANGED <<bCur, bSeq, stamp>>
            /\ AfterSyscall(p, [ps[p] EXCEPT !.pc = "U_fail",
                                             !.eff = "ENOENT"])
    /\ UnchangedDB /\ UnchangedGuards /\ UNCHANGED servedWrong

\* Phase 3: the name absent (SetNegative) if Owns(D); End; RefreshAttrs(D)
\* as a fill (BeginFill, then OpenNode and statx).
U3(p) ==
    /\ At(p, "U3")
    /\ LET r == ps[p] IN
       /\ Commit(Restore(r, IF Owns(r)
                            THEN [dbCur EXCEPT !.dent[r.n] = Absent]
                            ELSE dbCur), FALSE)
       /\ EndMutation(TRUE)
       /\ Syscall(p, [r EXCEPT !.pc = "U_stat", !.snap = seq + 1, !.mseq = 0,
                               !.was = FALSE])
    /\ UnchangedBacking /\ UNCHANGED <<servedWrong, stamp>>

(* Rename within D (DirCacheFS::Rename): flags 0, RENAME_NOREPLACE or     *)
(* RENAME_EXCHANGE (`fl`: "none", "noreplace", "exchange"; RenameFlags).  *)
(* RENAME_WHITEOUT, which dcfs refuses with EINVAL, is not modelled: an    *)
(* open question (docs/plan/notes/p6-rename-tests-design-2026-10-31.md,    *)
(* Q2). P6-S7: or between D and E (Cross: either name is E's), a move or  *)
(* an exchange; its phase 1 marks E as it marks D (RenameMarks), its       *)
(* phase 3 records each name if it owns that name's directory, and it     *)
(* refreshes D's attributes, then E's (RefreshAfterRename).                *)

\* After resolving the source: ENOENT, or resolve the destination.
R0(p) ==
    /\ At(p, "R0")
    /\ IF ps[p].res.k = "neg"
       THEN Reply(p, ps[p], Rep("ENOENT", {ps[p].res}))
       ELSE Then(p, [ps[p] EXCEPT !.pc = "LK", !.src = ps[p].res.o,
                                  !.res = NoRes, !.lk = ps[p].m,
                                  !.cont = "R1"])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>

\* After resolving the destination: a RENAME_EXCHANGE with none replies
\* ENOENT. Else phase 1 (cache::BeginRename): both names and D's
\* attributes unknown, D dirty (RenameMarks: what phase 1 writes of cache
\* d), then renameat2; an exchange keeps the destination it resolved
\* (`dst`). As in U1, the code's cannot refuse; without the lock,
\* Phase1Refusal where Phase1Verifies fails.
\* BugRenameStaleSource: no test, even without the lock (finding
\* rename_stale_source: phase 3 links the source it resolved under the new
\* name, which another rename moved meanwhile).
\* (P6-S7: and if a name is E's, E's attributes unknown and E dirty,
\* MarkUnknownE.)
MarkUnknownE(d, names) ==
    IF names \cap ENames # {}
    THEN [d EXCEPT !.eattrValid = FALSE, !.eattr = 0, !.edirty = TRUE]
    ELSE d
RenameMarks(r, d) == MarkUnknownE(MarkUnknown(d, {r.n, r.m}, TRUE), {r.n, r.m})
R1(p) ==
    /\ At(p, "R1")
    /\ LET r == ps[p] IN
       IF r.fl = "exchange" /\ r.res.k = "neg"
       THEN /\ Reply(p, r, Rep("ENOENT", {r.res}))
            /\ UnchangedDB /\ UnchangedGuards
       ELSE IF BugRenameStaleSource \/ Phase1Verifies(r)
       THEN /\ BeginWith(RenameMarks(r, dbCur), {r.n, r.m})
            /\ Syscall(p, [InFlight(r, "R_sys") EXCEPT
                             !.rsnap = 0,
                             !.dst = IF r.fl = "exchange" THEN r.res.o
                                     ELSE NoObj])
       ELSE /\ UnchangedDB /\ UnchangedGuards
            /\ Phase1Refusal(p, r, "R_wait")
    /\ UnchangedBacking /\ UNCHANGED <<servedWrong, stamp>>

\* Whether renameat2 may fail with an error the model does not tell apart
\* ("EREFUSED": ENOTEMPTY, EACCES, EXDEV, ENOSPC, ...), changing nothing:
\* off (the rename configurations: RenameCanRefuse <- CanFail).
RenameCanRefuse == FALSE
\* What renameat2(D, n, D, m) with flags fl makes of D's names o, when it
\* succeeds: a swap for RENAME_EXCHANGE, else m names what n named and n
\* nothing (RSys; RenameObservedAtomic).
RenamedNames(o, n, m, fl) ==
    IF fl = "exchange" THEN [o EXCEPT ![m] = o[n], ![n] = o[m]]
    ELSE [o EXCEPT ![m] = o[n], ![n] = NoObj]
\* Phase 2: renameat2(D, n, D, m, fl) on what the names hold now: ENOENT if
\* n is gone, or if m is for a RENAME_EXCHANGE; EEXIST if m exists for a
\* RENAME_NOREPLACE; ENOTDIR or EISDIR if m exists and is not of n's type
\* (a directory over a file, a file over a directory: rename(2); not for an
\* exchange, which swaps any two); else n's object moves over m
\* (RenamedNames: the two swap for an exchange). The kernel answers
\* ENOTDIR and EISDIR itself, before the request reaches dcfs
\* (vfs_rename's may_delete_dentry of the target, fs/namei.c:6133-6135 and
\* 3736-3742 of Linux 7.3-rc7); here the backing does, after phase 1, and the request
\* takes ENOENT's and EEXIST's failure path (R_fail): more than the code
\* does, where the kernel's refusal reaches no phase 1. A rename across D
\* and E changes E's attributes (its mtime, ctime and, for a directory,
\* nlink) with D's.
RenameTypeError(o, t) ==
    IF IsDir(o) /\ ~IsDir(t) THEN "ENOTDIR" ELSE "EISDIR"
RSys(p) ==
    /\ At(p, "R_sys")
    /\ LET r == ps[p]
           o == bCur.names[r.n]
           t == bCur.names[r.m]
           fails == IF o = NoObj THEN "ENOENT"
                    ELSE IF r.fl = "exchange" /\ t = NoObj
                    THEN "ENOENT"
                    ELSE IF r.fl = "noreplace" /\ t # NoObj
                    THEN "EEXIST"
                    ELSE IF r.fl # "exchange" /\ t # NoObj
                            /\ IsDir(o) # IsDir(t)
                    THEN RenameTypeError(o, t)
                    ELSE None
           Failed(e) ==
               /\ UNCHANGED <<bCur, bSeq, stamp>>
               /\ AfterSyscall(p, [r EXCEPT !.pc = "R_fail", !.eff = e])
       IN \/ /\ fails = None
             /\ stamp' = stamp + 1
             /\ MutSyscall(p, [r EXCEPT !.pc = "R3", !.eff = "ok"],
                   [bCur EXCEPT !.names = RenamedNames(@, r.n, r.m, r.fl),
                               !.ver = stamp,
                               !.ever = IF Cross(r) THEN stamp ELSE @])
          \/ fails # None /\ Failed(fails)
          \/ RenameCanRefuse /\ Failed("EREFUSED")
    /\ UnchangedDB /\ UnchangedGuards /\ UNCHANGED servedWrong

\* Phase 3, one transaction: m -> the source (resolved before phase 1, and
\* verified by it) if the mutation Owns m's directory, n absent, or for an
\* exchange n -> the destination, if it Owns n's (each directory's test of
\* its own guard, R3Owns: D's or E's). End; RefreshAfterRename's
\* RefreshAttrs(D) as a fill.
R3Owns(r, x) == IF x \in ENames THEN OwnsE(r) ELSE Owns(r)
R3(p) ==
    /\ At(p, "R3")
    /\ LET r == ps[p]
           d1 == IF R3Owns(r, r.m) THEN [dbCur EXCEPT !.dent[r.m] = r.src]
                 ELSE dbCur
           d2 == IF R3Owns(r, r.n)
                 THEN [d1 EXCEPT !.dent[r.n] = IF r.fl = "exchange" THEN r.dst
                                               ELSE Absent]
                 ELSE d1
       IN
       /\ Commit(Restore(r, d2), FALSE)
       /\ EndMutationOf(r, TRUE)
       /\ Syscall(p, [r EXCEPT !.pc = "R_stat", !.snap = seq + 1, !.mseq = 0,
                               !.emseq = 0, !.src = NoObj, !.dst = NoObj,
                               !.was = FALSE])
    /\ UnchangedBacking /\ UNCHANGED <<servedWrong, stamp>>

\* Phase 3's transaction fails after the rename's syscall (a full cache
\* disk; audit-races F7, rename.sh's phase3-failure-still-succeeds):
\* nothing is committed, the names stay unknown, Mutation::End, and the
\* refresh and the reply (0) as after R3. Phase3CanFail enables it, and a
\* create's (FCRecFailed): off but in the configurations of step 23.11 and
\* the rename configurations.
Phase3CanFail == FALSE
R3Failed(p) ==
    /\ Phase3CanFail /\ At(p, "R3")
    /\ EndMutationOf(ps[p], TRUE)
    /\ Syscall(p, [ps[p] EXCEPT !.pc = "R_stat", !.snap = seq + 1, !.mseq = 0,
                                !.emseq = 0, !.src = NoObj, !.dst = NoObj,
                                !.was = FALSE])
    /\ UnchangedBacking /\ UnchangedDB /\ UNCHANGED <<servedWrong, stamp>>

\* RefreshAfterRename: D's refresh, as FillAttrsAndReply; for a rename
\* across D and E (P6-S7) E's after it, with its own fill snapshot
\* (cache::BeginFill of E, in the same stretch of code as D's FillAttrs),
\* its statx and FillAttrs(E), then the reply (REStat, REFill).
\* The order is abstracted: the code refreshes `parent`, then `newparent`
\* (dir_cache_fs.cc:1490-1493), so for a rename from E to D it refreshes E
\* first, and the model always refreshes D first. Sound, since each refresh
\* is its own snapshot (BeginFill), statx and FillAttrs of one directory,
\* recorded only under that directory's guard (CanFill, EFillAllowed), and
\* reads or writes nothing of the other's; the two steps commute, and an
\* interleaved step of another request sees either order's states in both.
RFill(p) ==
    /\ At(p, "R_fill")
    /\ LET r == ps[p] IN
       IF Cross(r)
       THEN /\ IF CanFill(r.snap)
               THEN Commit([dbCur EXCEPT !.attrValid = TRUE, !.attr = r.rdVer],
                           FALSE)
               ELSE UnchangedDB
            /\ Syscall(p, [r EXCEPT !.pc = "RE_stat", !.snap = ge.seq])
            /\ UnchangedBacking /\ UnchangedGuards
            /\ UNCHANGED <<servedWrong, stamp>>
       ELSE FillAttrsAndReply(p, "R_fill")
\* A statx of E.
REStat(p) ==
    /\ At(p, "RE_stat")
    /\ AfterSyscall(p, [ps[p] EXCEPT !.pc = "RE_fill", !.rdVer = bCur.ever])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>
\* backing::FillAttrs(E) if CanFillE (known_bugs/rename_e_fill_unguarded
\* overrides it), then the reply.
EFillAllowed(s) == CanFillE(s)
REFill(p) ==
    /\ At(p, "RE_fill")
    /\ IF EFillAllowed(ps[p].snap)
       THEN Commit([dbCur EXCEPT !.eattrValid = TRUE, !.eattr = ps[p].rdVer],
                   FALSE)
       ELSE UnchangedDB
    /\ Reply(p, ps[p], Rep("ok", {}))
    /\ UnchangedBacking /\ UnchangedGuards /\ UNCHANGED <<servedWrong, stamp>>

\* After a failed rename re-resolved n: re-resolve m too.
RFail2(p) ==
    /\ At(p, "R_fail2")
    /\ Then(p, [ps[p] EXCEPT !.pc = "LK", !.lk = ps[p].m, !.cont = "Reply",
                             !.res = NoRes, !.src = NoObj, !.dst = NoObj])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>

(***************************************************************************)
(* A sync point (backing::SyncBacking), from the periodic                  *)
(* DirCacheFS::MaybeSyncNow. Other requests run while it waits on syncfs,  *)
(* as they will under coroutines. The kernel's FSYNC and FSYNCDIR are no   *)
(* sync point (step 25.28b): FsyncFrom below.                              *)
(***************************************************************************)

\* cache::BeginSync (the guards' clock, in `snap`; D's row in the snapshot
\* of the dirty set is implied: D only becomes dirty through a phase 1,
\* which moves the clock; E's clock, P6-S7, in `snapE`, likewise), then
\* syncfs(2): every backing write so far is durable (SyncBarrier).
S1From(p, r) ==
    /\ bSeq' = SyncBarrier(r)
    /\ Syscall(p, [r EXCEPT !.pc = "S2", !.snap = seq, !.snapE = ge.seq,
                             !.fsnap = fm.seq,
                             !.fheld = fm.held > 0,
                             !.fdirty = dbCur.fDirty # "no"])
    /\ UNCHANGED bCur /\ UnchangedDB /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>

\* cache::ClearDirty, at normal durability: D's row goes only if no mutation
\* of D began or ended since BeginSync and none is in flight (CanFill's
\* test, with the snapshot); otherwise its syscall may have come after the
\* syncfs started. Context::dirty.durable is cleared either way.
\* BugSyncIgnoresMutations: the old ClearDirty, which kept only writable
\* opens (finding sync_during_mutation).
\* F's row (step 23.8) is covered on the same terms (it was in BeginSync's
\* snapshot of the dirty set: `fdirty`; a cold open's mark moves no clock),
\* and goes only if F was not open (dcfs held no descriptor for it) at
\* BeginSync nor now (cache::SyncSnapshot::open_files, Context::open_files):
\* the kernel may have read it after the syncfs began. A covered row of an
\* open F stays as atime-only (the syncfs covered the mutation it stood
\* for: it must not drive further sync points). SyncKeepsHeld(r) is the
\* test; known_bugs/atime_sync_clears_held overrides it.
SyncKeepsHeld(r) == r.fheld \/ fm.held > 0
\* Context::dirty.durable is cleared at every sync point (step 23.11:
\* known_bugs/borndirty_sync_keeps_durable overrides it with TRUE).
SyncKeepsDurable == FALSE
\* E's row (P6-S7) goes on E's own guard (ClearDirty's CanFill of each
\* row's id): no mutation of E began or ended since BeginSync (`snapE`)
\* and none is in flight. known_bugs/rename_sync_clears_e overrides it.
SyncClearsE(r) ==
    BugSyncIgnoresMutations \/ (ge.inflight = 0 /\ ge.seq <= r.snapE)
S2(p) ==
    /\ At(p, "S2")
    /\ LET r == ps[p]
           clear == BugSyncIgnoresMutations \/ (inflight = 0 /\ seq <= r.snap)
           clearE == SyncClearsE(r)
           coveredF == r.fdirty /\ fm.inflight = 0 /\ fm.seq <= r.fsnap
           fd == dbCur.fDirty
       IN Commit([dbCur EXCEPT !.dirty = IF clear THEN FALSE ELSE dbCur.dirty,
                               !.edirty = IF clearE THEN FALSE
                                          ELSE dbCur.edirty,
                               !.fDirty =
                                 IF ~coveredF THEN fd
                                 ELSE IF ~SyncKeepsHeld(r) THEN "no"
                                 ELSE IF fd = "mut" THEN "atime" ELSE fd],
                 FALSE)
    /\ durableD' = FALSE
    /\ fm' = [fm EXCEPT !.durable = SyncKeepsDurable /\ @, !.expired = FALSE]
    /\ ge' = [ge EXCEPT !.durable = FALSE]
    /\ Reply(p, ps[p], Rep("ok", {}))
    /\ UnchangedBacking /\ UNCHANGED <<seq, inflight, eseq, servedWrong, stamp>>

\* The periodic sync point's durable point of the cache (step 25.28b,
\* DirCacheFS::MakeCacheDurable: an fsync of its WAL): every commit so far
\* is durable. In the code it runs after the reply of the request whose
\* start ran the sync point, before the next request is read
\* (DirCacheFS::FinishSyncPoint); here it may run at any moment no request
\* is between two syscalls, which covers that. When it runs, and the bound
\* on what a power loss loses that this gives, is durability.tla's subject.
CacheDurable ==
    /\ mode = "up" /\ running = None
    /\ dbOpts' = {dbCur}
    /\ UNCHANGED <<bCur, bSeq, dbCur, mode, seq, inflight, eseq, durableD, ge,
                   running, ps, servedWrong, fm, stamp, muts, crashes>>

(***************************************************************************)
(* The kernel's FSYNC of the file a name of D holds ("fsync") and its      *)
(* FSYNCDIR of D ("fsyncdir") (step 25.28b; DirCacheFS::Fsync, Fsyncdir):  *)
(* the fsync it asked for, passed through (FsyncOnly), then the cache's    *)
(* durable point and the reply. A sync point with no syncfs: the dirty set *)
(* stays. A power loss after the reply may still lose what the backing     *)
(* filesystem's fsync does not make durable (the no_stronger litmus        *)
(* configurations, MClitmus.tla).                                          *)
(***************************************************************************)

\* Whether an FSYNC runs a syncfs as well (before step 25.28b it did:
\* its fsync, then syncfs and the dirty set's clearing). Not the code;
\* known_bugs/sync_by_file_fsync overrides it, with the fsync as the sync
\* point's only barrier (SyncBarrier <- FsyncOnly).
FsyncSyncPoint == FALSE

\* Whether an FSYNC replies without the cache's durable point. Not the
\* code; known_bugs/fsync_skips_durable_point overrides it, and
\* FsyncedCacheDurable catches it.
FsyncSkipsDurablePoint == FALSE

\* The fsync.
FsyncFrom(p, r) ==
    /\ bSeq' = FsyncOnly(r)
    /\ Syscall(p, [r EXCEPT !.pc = "Y_reply"])
    /\ UNCHANGED bCur /\ UnchangedDB /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>

\* The cache's durable point (CacheDurable's effect), and the reply. The
\* code skips the WAL's fsync when nothing committed since its last durable
\* point, and dbOpts is {dbCur} already then.
FsyncDurable(p) ==
    /\ At(p, "Y_reply")
    /\ dbOpts' = IF FsyncSkipsDurablePoint THEN dbOpts ELSE {dbCur}
    /\ Reply(p, ps[p], Rep("ok", {}))
    /\ UNCHANGED <<bCur, bSeq, dbCur>> /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>

(***************************************************************************)
(* A write to the file a name of D holds (step 12.8): the kernel's WRITE   *)
(* through the file's writable open, which reaches the backing file by     *)
(* passthrough. It changes only the file's data, which no record of D's   *)
(* covers (the open's phase 1, BeginWriting, and its release are the       *)
(* file's, and files are not modelled: README, "abstractions"); it is      *)
(* here so that the crash regimes have data to reorder against D's         *)
(* entries (the litmus configurations, MClitmus.tla).                      *)
(***************************************************************************)

\* The write: the whole block (one write of new contents). The model
\* writes the file the name holds when the write runs: ENOENT if none
\* (the open by name failed).
WSys(p) ==
    /\ At(p, "W_sys")
    /\ LET o == bCur.names[ps[p].n] IN
       IF o # NoObj
       THEN /\ stamp' = stamp + 1
            /\ MutSyscall(p, [ps[p] EXCEPT !.pc = "W_reply", !.eff = "ok"],
                          [bCur EXCEPT !.data[o] = stamp])
       ELSE /\ UNCHANGED <<bCur, bSeq, stamp>>
            /\ AfterSyscall(p, [ps[p] EXCEPT !.pc = "W_reply",
                                             !.eff = "ENOENT"])
    /\ UnchangedDB /\ UnchangedGuards /\ UNCHANGED servedWrong

\* The reply: what the write returned.
WReply(p) ==
    /\ At(p, "W_reply")
    /\ Reply(p, ps[p], Rep(ps[p].eff, {}))
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>

(***************************************************************************)
(* FUSE_INTERRUPT (Phase 22; docs/design.md, "Cancellation"): an interrupt *)
(* arriving during a request (InterruptArrives) is acted on. After it, the *)
(* request takes at most Run(kind) more backing syscalls (InterruptBound), *)
(* and it eventually replies, EINTR if it reaches an interruption point    *)
(* (InterruptedReplies, InterruptActedOn). The interruption points, the    *)
(* mutation phases around a syscall and the counting of steps are in       *)
(* formal/README.md, "Timely interrupts", with the known bugs.             *)
(***************************************************************************)

\* (InterruptPcs, Sees and Proceeds are defined before At.)
AfterSyscallPcs == {"C_probe", "C_rec", "U3", "R3", "A3"}

\* The kernel's FUSE_INTERRUPT for the request in slot p arrives, at any
\* moment while it is in flight, once (libfuse marks the request; a second
\* signal changes nothing). It changes nothing the code has acted on: the
\* request goes on until its next interruption point. The environment's
\* step, not the daemon's (no `running`). (A slot is in flight only while
\* serving: a crash empties them, and the shutdown waits for them.)
CanArriveAnywhere(p) == Interrupts /\ ps[p].pc # "idle" /\ ~ps[p].intr
CanArrive(p) == CanArriveAnywhere(p)

\* The pcs whose step neither makes a backing syscall (Counted) nor is an
\* interruption point: no step from them reads `intr`.
QuietPcs ==
    {"LK", "RN_commit", "RD", "RDP_fill", "GA_fill", "C_rec", "C_fill",
     "C_fail", "U1", "U3", "U_fill", "U_fail", "U_wait", "R0", "R1", "R3",
     "R_fill", "RE_fill", "R_fail", "R_fail2", "R_wait", "A3", "A_fill", "S2",
     "W_reply", "FR_fill",
     "FG_fill", "FG_rfill", "FS_end", "FS_fill", "FC_rec", "FC_mark",
     "FC_fail", "FL_commit", "Y_reply"}
ASSUME QuietPcs \cap InterruptPcs = {}
\* The safety configurations' arrival (MC_interrupt.cfg and the others:
\* CanArrive <- CanArriveWhereItMatters; step 22.5): only where the
\* request's next step reads `intr`, and only when it could take that step
\* (Free(p) and the daemon up, which every request step needs). An arrival
\* elsewhere changes nothing until the request reaches such a state, and
\* commutes with every other slot's steps, so it is the same as arriving
\* there: no state of the full arrival that an invariant reads is lost
\* (InterruptBound reads `nsys`, which only a Counted step changes). Wrong
\* by default in the safe direction: a pc left out of QuietPcs only adds
\* states. Not for liveness, whose fairness can tell the two apart: the
\* liveness configurations keep CanArrive.
CanArriveWhereItMatters(p) ==
    /\ CanArriveAnywhere(p) /\ Free(p) /\ mode = "up"
    /\ ps[p].pc \notin QuietPcs
                    \ (IF BugInterruptAfterSyscall THEN AfterSyscallPcs ELSE {})
InterruptArrives(p) ==
    /\ CanArrive(p)
    /\ ps' = [ps EXCEPT ![p].intr = TRUE]
    /\ UNCHANGED <<bCur, bSeq, dbCur, dbOpts, mode, seq, inflight, eseq,
                   durableD, ge, running, servedWrong, fm, stamp, muts,
                   crashes>>

\* Putting a rename's source name back (the only resolved name the model
\* keeps past phase 1): what cancelling the mutation would do.
UndoRename(r, d) ==
    IF r.kind = "rename" THEN [d EXCEPT !.dent[r.n] = r.src] ELSE d

\* Whether the request an interruption point stopped replies (its EINTR).
\* known_bugs/interrupt_not_replied overrides it: the interruption point
\* stops the request, which then never replies.
InterruptReplies == TRUE

\* An interruption point finds the request in slot p (slot state r)
\* interrupted and acts: EINTR, a mutation past phase 1 Ending first (D's,
\* or F's for a setattr of F: FSetFrom's phase 1 is F's alone). Trace.tla
\* also takes it, after CanArrive, for an arrival and the act in one event
\* (T_Interrupt).
InterruptFrom(p, r) ==
    /\ InterruptReplies /\ mode = "up" /\ Free(p)
    /\ \/ r.pc \in InterruptPcs
       \/ BugInterruptAfterSyscall /\ r.pc \in AfterSyscallPcs
    /\ LET mutating == r.mseq # 0
           undo == mutating /\ (BugInterruptUndo \/ r.pc \in AfterSyscallPcs)
       IN /\ IF BugInterruptLeaksGuard THEN UnchangedGuards
             ELSE IF mutating THEN EndMutationOf(r, r.kind \in EntriesKinds)
             ELSE IF r.pc = "FS_sys" THEN FEndMutation
             ELSE UnchangedGuards
          /\ IF undo THEN Commit(UndoRename(r, dbCur), FALSE) ELSE UnchangedDB
    /\ Reply(p, r, Rep("EINTR", {}))
    /\ UnchangedBacking /\ UNCHANGED <<servedWrong, stamp, mode, muts, crashes>>

Interrupt(p) == Sees(ps[p]) /\ InterruptFrom(p, ps[p])

(***************************************************************************)
(* Access times of a file (step 23.8; docs/design.md, "Access times").     *)
(* F is a regular file: its attributes are a stamp that changes with each *)
(* read through passthrough (its access time; FRead, the kernel's: dcfs   *)
(* never sees it, and the backing filesystem writes it back lazily, so it  *)
(* is durable only after a later syncfs) and each setattr through dcfs    *)
(* (fset). While dcfs holds F's backing descriptor (fm.held > 0) its       *)
(* attributes come from a statx of it, a "held fill", which is always     *)
(* current: at the release (FR_ steps) and for a getattr (FG_). Any      *)
(* F's attributes while it is held marks its row dirty, atime only, and    *)
(* advances its guard (cache::MarkAtimeDirty), so that a sync point that   *)
(* began before keeps the row; so does a cold open, before the kernel can *)
(* read; a sync point keeps the row while F is held. An atime-only row     *)
(* does not drive a sync point (SyncDriven). The F requests interleave     *)
(* with D's and with each other at their syscalls; F has no names, and   *)
(* its guard is its own (FillGuards::touched[F], inflight[F]).            *)
(***************************************************************************)

\* A sync point runs only for a row that is not atime-only (Context::
\* dirty.any): one of D's, or F's mutation row; or for F's atime-only row
\* once it is older than the dirtytime expiry (`expired`: the kernel writes
\* it back by then anyway). (With no row at all the model lets one run, as
\* it always did: it changes nothing then.)
SyncDriven == dbCur.dirty \/ dbCur.fDirty # "atime" \/ fm.expired

\* The prune of the fill guards (Touch, at FillGuards::max_touched
\* entries), by a guard event of some inode the model does not hold, under
\* no lock of D's: `touched` cleared and the floor raised, so every
\* snapshot taken before is stale (CanFill, CanFillF) and no mutation in
\* flight Owns D any more (Mutation::Owns finds no `touched` entry).
Prune ==
    /\ "prune" \in Requests /\ mode = "up" /\ running = None
    /\ muts < MaxMutations
    /\ muts' = muts + 1
    /\ seq' = seq + 1 /\ fm' = [fm EXCEPT !.seq = @ + 1]
    /\ ge' = IF ENames = {} THEN ge ELSE [ge EXCEPT !.seq = @ + 1]
    /\ UNCHANGED <<bCur, bSeq, dbCur, dbOpts, mode, inflight, eseq,
                   durableD, running, ps, servedWrong, stamp, crashes>>

\* Time passes: F's atime-only row reaches the dirtytime expiry.
AtimeExpiry ==
    /\ mode = "up" /\ running = None
    /\ dbCur.fDirty = "atime" /\ ~fm.expired
    /\ fm' = [fm EXCEPT !.expired = TRUE]
    /\ UNCHANGED <<bCur, bSeq, dbCur, dbOpts, mode, seq, inflight, eseq,
                   durableD, ge, running, ps, servedWrong, stamp, muts,
                   crashes>>

\* cache::CanFill for F.
CanFillF(s) == fm.inflight = 0 /\ fm.seq <= s

\* F's row marked dirty, atime only (a mutation's row stays one).
AtimeDirty(d) == IF d.fDirty = "no" THEN "atime" ELSE d.fDirty

\* Serving F's attributes from the cache: wrong if ahead of the backing
\* filesystem, or behind it with no power loss to explain it.
ServeF(v) ==
    servedWrong' = (servedWrong \/ v > bCur.f \/ v < bCur.fs \/ ~bCur.fn
                                \/ (v # bCur.f /\ ~fm.lost))

UnchangedD == UNCHANGED <<seq, inflight, eseq, durableD, ge>>

\* An F request (slot state r) replies. Its answer (F's attributes) is not
\* one of the reply ghost's (ReplyObservable checks D's); ServeF and
\* FileExact check what F's attributes are served as.
FReply(p, r) == Reply(p, r, Rep(IF r.eff = None THEN "ok" ELSE r.eff, {}))

\* DirCacheFS::Open of F. A cold one (dcfs holds nothing) marks F's row
\* dirty, atime only, at normal durability, before the reply: from then on
\* the kernel may read. It records nothing, so it does not touch F's guard
\* (GuardTouch::kNone: a sync point keeps an open file's row anyway). The
\* reopen by handle is no step of its own here (nothing reads its result).
\* OpenMark is that mark; known_bugs/atime_open_not_dirty overrides it.
OpenMark ==
    /\ Commit([dbCur EXCEPT !.fDirty = AtimeDirty(dbCur)], FALSE)
    /\ fm' = [fm EXCEPT !.opens = @ + 1, !.held = @ + 1]
FOpen(p, r) ==
    /\ IF fm.held = 0
       THEN OpenMark
       ELSE UnchangedDB /\ fm' = [fm EXCEPT !.opens = @ + 1, !.held = @ + 1]
    /\ FReply(p, r)
    /\ UnchangedBacking /\ UnchangedD /\ UNCHANGED <<servedWrong, stamp>>

\* A read through one of the kernel's open files of F (passthrough): the
\* backing filesystem stamps F's access time, in memory.
FRead ==
    /\ mode = "up" /\ running = None /\ fm.opens > 0 /\ muts < MaxMutations
    /\ BWrite([bCur EXCEPT !.f = stamp])
    /\ stamp' = stamp + 1 /\ muts' = muts + 1
    /\ UNCHANGED <<dbCur, dbOpts, mode, seq, inflight, eseq, durableD, ge, fm,
                   running, ps, servedWrong, fm, crashes>>

\* backing::FillHeldAttrs, given what its statx read (r.rdVer, its snapshot
\* r.fsnap): nothing if the row has exactly that; else, in one transaction,
\* the attributes if CanFill(F) (else unknown), and the row dirty, atime
\* only; F's guard advances (also with a mutation in flight: its phase 3
\* must not record what it read before the reads seen here). `held` is
\* what the step does to fm.held (a release ends a hold). HeldFillMark is
\* the record; known_bugs/atime_held_fill_not_dirty overrides it.
HeldFillMark(r, ok) ==
    /\ Commit([dbCur EXCEPT !.fValid = ok,
                            !.fAttr = IF ok THEN r.rdVer ELSE 0,
                            !.fDirty = AtimeDirty(dbCur)], FALSE)
    /\ fm' = [fm EXCEPT !.held = @ - r.frel, !.seq = @ + 1, !.lost = FALSE]
HeldFill(r) ==
    IF dbCur.fValid /\ dbCur.fAttr = r.rdVer
    THEN UnchangedDB /\ fm' = [fm EXCEPT !.held = @ - r.frel]
    ELSE HeldFillMark(r, CanFillF(r.fsnap))

\* backing::FillAttrs of F (a refresh by handle): if CanFill(F), the
\* attributes; if F is held then (Context::open_files), also the row dirty,
\* atime only, and F's guard advanced (cache::UpdateAttr's MarkIfOpen).
FillF(r) ==
    IF CanFillF(r.fsnap)
    THEN /\ Commit([dbCur EXCEPT !.fValid = TRUE, !.fAttr = r.rdVer,
                                 !.fDirty = IF fm.held > 0
                                            THEN AtimeDirty(dbCur)
                                            ELSE dbCur.fDirty], FALSE)
         /\ fm' = [fm EXCEPT !.seq = IF fm.held > 0 THEN @ + 1 ELSE @,
                             !.lost = FALSE]
    ELSE UnchangedDB /\ UNCHANGED fm

\* A statx of F (the label says for which step): the stamp, and F's
\* snapshot (taken in the same step: see the abstractions).
FStat(p, label, next) ==
    /\ At(p, label)
    /\ AfterSyscall(p, [ps[p] EXCEPT !.pc = next, !.rdVer = bCur.f,
                                     !.fsnap = fm.seq])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>

\* DirCacheFS::Release of F (one open): the kernel's file is gone; the held
\* fill, through the descriptor dcfs still holds; then the hold ends.
FReleaseFrom(p, r) ==
    /\ fm' = [fm EXCEPT !.opens = @ - 1]
    /\ Syscall(p, [r EXCEPT !.pc = "FR_stat", !.frel = 1])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedD
    /\ UNCHANGED <<servedWrong, stamp>>
FRFill(p) ==
    /\ At(p, "FR_fill")
    /\ HeldFill(ps[p])
    /\ FReply(p, ps[p])
    /\ UnchangedBacking /\ UnchangedD /\ UNCHANGED <<servedWrong, stamp>>

\* DirCacheFS::Getattr of F: while held, a held fill, answered from its
\* statx; else from the cache if valid; else a refresh by handle (a fill).
FGetattrFrom(p, r) ==
    /\ IF fm.held > 0
       THEN NoServe /\ Syscall(p, [r EXCEPT !.pc = "FG_stat"])
       ELSE IF dbCur.fValid
       THEN ServeF(dbCur.fAttr) /\ FReply(p, r)
       ELSE NoServe /\ Syscall(p, [r EXCEPT !.pc = "FG_rstat"])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards /\ UNCHANGED stamp
FGFill(p) ==
    /\ At(p, "FG_fill")
    /\ HeldFill(ps[p])
    /\ FReply(p, ps[p])
    /\ UnchangedBacking /\ UnchangedD /\ UNCHANGED <<servedWrong, stamp>>
FGRFill(p) ==
    /\ At(p, "FG_rfill")
    /\ FillF(ps[p])
    /\ FReply(p, ps[p])
    /\ UnchangedBacking /\ UnchangedD /\ UNCHANGED <<servedWrong, stamp>>

\* DirCacheFS::Setattr of F (utimensat through dcfs, say): phase 1 (F's
\* attributes unknown, its row a mutation's, committed kSync unless F is
\* durably dirty), the syscall, Mutation::End, then the refresh by handle
\* as an ordinary fill.
\* (Step 23.11: F counts as durably dirty also from its born-dirty create
\* on, fm.durable; FSetSync is the rule, which
\* known_bugs/borndirty_trusts_any_row overrides.)
FSetSync == ~fm.durable
FSetFrom(p, r) ==
    /\ LET sync == FSetSync
       IN /\ Commit([dbCur EXCEPT !.fValid = FALSE, !.fAttr = 0,
                                  !.fDirty = "mut"], sync)
          /\ fm' = [fm EXCEPT !.durable = @ \/ sync, !.seq = @ + 1,
                              !.inflight = @ + 1, !.lost = FALSE]
    /\ Syscall(p, [r EXCEPT !.pc = "FS_sys"])
    /\ UnchangedBacking /\ UnchangedD /\ UNCHANGED <<servedWrong, stamp>>
FSSys(p) ==
    /\ At(p, "FS_sys")
    /\ BWrite([bCur EXCEPT !.f = stamp, !.fs = stamp])
    /\ stamp' = stamp + 1
    /\ AfterSyscall(p, [ps[p] EXCEPT !.pc = "FS_end"])
    /\ UnchangedDB /\ UnchangedGuards /\ UNCHANGED servedWrong
FSEnd(p) ==
    /\ At(p, "FS_end")
    /\ FEndMutation
    /\ Syscall(p, [ps[p] EXCEPT !.pc = "FS_stat"])
    /\ UnchangedBacking /\ UnchangedDB
    /\ UNCHANGED <<servedWrong, stamp>>
FSFill(p) ==
    /\ At(p, "FS_fill")
    /\ FillF(ps[p])
    /\ FReply(p, ps[p])
    /\ UnchangedBacking /\ UnchangedD /\ UNCHANGED <<servedWrong, stamp>>

(***************************************************************************)
(* Born-dirty create (step 23.11; docs/design.md, "Phase 3"). F may not   *)
(* exist yet: `fcreate` creates it under its name in D. Its phase 1 is    *)
(* D's (cache::BeginCreate: F's name and D's attributes unknown, D dirty, *)
(* kSync unless D is durably dirty); then the syscall; then              *)
(* backing::RecordNewChild: a probe, and phase 3, ONE transaction at      *)
(* normal durability inserting F's row (its attributes, if F's guard      *)
(* allows), F's dentry in D (if the mutation Owns D) and F's dirty mark.  *)
(* So every database state a crash may leave has F's row with its mark,  *)
(* or no row: F's row is born dirty, and counts as durably dirty from     *)
(* then on (fm.durable: Context::dirty.durable), so that BeginWriting (the *)
(* model's fset) needs no fsync. `flookup`, a lookup of F's name          *)
(* (backing::ResolveName, RecordChild; it stands for a listing of D too), *)
(* is the fill of the audit's gap G5: between the create's syscall and   *)
(* its phase 3 it may insert F's row first. Which marks it gets is        *)
(* FillMarks.                                                             *)
(***************************************************************************)

\* Where F starts: existing, with its row (the configurations of step
\* 23.8), or not yet created (FALSE: the configurations of step 23.11).
FInitExists == TRUE
\* Phase 3 is one transaction (known_bugs/borndirty_two_commits: two, the
\* row then the mark).
Phase3Split == FALSE
\* Phase 3 makes F durably dirty (the code half adds the born-dirty row to
\* Context::dirty.durable).
BornDurable == TRUE

\* RecordChild's rules for the row of a child a fill records (dirOk: the
\* parent's CanFill; childOk: the child's). ChildFilled: whether its
\* attributes are recorded (the code: childOk; MC.tla's
\* ChildFilledIfDirOk, the audit's rule A: only if dirOk too). FillMarks:
\* whether a row the fill inserts is born dirty (the rule chosen: when its
\* parent is dirty, i.e. a create in it may not be durable yet;
\* known_bugs/borndirty_fill_unmarked: never, the code today; MC.tla's
\* FillMarksIfDirNotOk, the audit's rule B: when the parent's fill is
\* refused).
ChildFilled(dirOk, childOk) == childOk
FillMarks(newRow, dirOk) == newRow /\ dbCur.dirty

\* Phase 1, then the syscall.
FCreateFrom(p, r) ==
    LET sync == ~durableD /\ ~BugPhase1NotDurable
    IN /\ Commit([MarkUnknown(dbCur, {}, TRUE) EXCEPT !.fDent = "unknown"],
                 sync)
       /\ durableD' = (durableD \/ sync)
       /\ seq' = seq + 1 /\ inflight' = inflight + 1 /\ eseq' = eseq + 1
       /\ UNCHANGED <<fm, ge>>
       /\ Syscall(p, InFlight(r, "FC_sys"))
       /\ UnchangedBacking /\ UNCHANGED <<servedWrong, stamp>>

\* Phase 2: the create (openat O_CREAT|O_EXCL, mknodat, ...): EEXIST if F
\* exists. F's attributes are new; D's change.
FCSys(p) ==
    /\ At(p, "FC_sys")
    /\ IF ~bCur.fn
       THEN /\ stamp' = stamp + 1
            /\ MutSyscall(p, [ps[p] EXCEPT !.pc = "FC_probe", !.eff = "ok"],
                          [bCur EXCEPT !.fn = TRUE, !.f = stamp,
                                       !.fs = stamp, !.ver = stamp])
       ELSE /\ UNCHANGED <<bCur, bSeq, stamp>>
            /\ AfterSyscall(p, [ps[p] EXCEPT !.pc = "FC_fail",
                                             !.eff = "EEXIST"])
    /\ UnchangedDB /\ UnchangedGuards /\ UNCHANGED servedWrong

\* RecordNewChild's snapshot and probe (one step, as ResolveProbe).
FCProbe(p) ==
    /\ At(p, "FC_probe")
    /\ AfterSyscall(p, [ps[p] EXCEPT !.pc = "FC_rec", !.fsnap = fm.seq,
                                     !.rdVer = bCur.f])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>

\* Phase 3 (RecordNewChild's transaction): the row (upserted: a fill may
\* have inserted it), its attributes if F's guard allows, the dentry if
\* Owns(D), and the mark; then Mutation::End. F is durably dirty from then
\* on only if this transaction inserted the row (BornHere: UpsertInode
\* says so): a row a fill inserted before may have had its mark cleared by
\* a sync point meanwhile, and a crash may still leave it so, clean.
\* With Phase3Split, the mark is a second transaction (FC_mark).
BornHere(r) == ~dbCur.fRow
FCRec(p) ==
    /\ At(p, "FC_rec")
    /\ LET r == ps[p]
           ok == CanFillF(r.fsnap)
           row == [dbCur EXCEPT !.fRow = TRUE, !.fValid = ok,
                                !.fAttr = IF ok THEN r.rdVer ELSE 0,
                                !.fDent = IF Owns(r) THEN "present" ELSE @]
       IN IF Phase3Split
          THEN /\ Commit(row, FALSE)
               /\ Then(p, [r EXCEPT !.pc = "FC_mark",
                                     !.fheld = BornHere(r)])
               /\ UNCHANGED <<seq, inflight, eseq, durableD, ge, fm>>
          ELSE /\ Commit([row EXCEPT !.fDirty = "mut"], FALSE)
               /\ seq' = seq + 1 /\ inflight' = inflight - 1
               /\ eseq' = eseq + 1
               /\ fm' = [fm EXCEPT !.durable = @ \/ (BornDurable
                                                     /\ BornHere(r))]
               /\ UNCHANGED <<durableD, ge>>
               /\ FReply(p, r)
    /\ UnchangedBacking /\ UNCHANGED <<servedWrong, stamp>>
FCMark(p) ==
    /\ At(p, "FC_mark")
    /\ Commit([dbCur EXCEPT !.fDirty = "mut"], FALSE)
    /\ seq' = seq + 1 /\ inflight' = inflight - 1 /\ eseq' = eseq + 1
    \* (`fheld` carries BornHere from the first transaction.)
    /\ fm' = [fm EXCEPT !.durable = @ \/ (BornDurable /\ ps[p].fheld)]
    /\ UNCHANGED <<durableD, ge>>
    /\ FReply(p, ps[p])
    /\ UnchangedBacking /\ UNCHANGED <<servedWrong, stamp>>
\* Phase 3 fails after the create's syscall (the review of step 23.11, path
\* B: RecordNewChild's transaction fails, e.g. a full cache disk): nothing
\* is committed, Mutation::End, and the reply is EEXIST
\* (CreatedButNotCompleted, step 11.4: true at the reply, and the kernel
\* then drops its negative dentry, so the next lookup asks dcfs). F's name
\* stays unknown and D dirty, as after a daemon crash at that point.
\* Phase3CanFail (R3Failed's) enables it.
FCRecFailed(p) ==
    /\ Phase3CanFail /\ At(p, "FC_rec")
    /\ EndMutation(TRUE)
    /\ Reply(p, ps[p], Rep("EEXIST", {}))
    /\ UnchangedBacking /\ UnchangedDB /\ UNCHANGED <<servedWrong, stamp>>

\* A failed create: Mutation::End; the error is replied (the model leaves
\* F's dentry unknown: no re-resolve).
FCFail(p) ==
    /\ At(p, "FC_fail")
    /\ EndMutation(TRUE)
    /\ FReply(p, ps[p])
    /\ UnchangedBacking /\ UnchangedDB /\ UNCHANGED <<servedWrong, stamp>>

\* The lookup of F's name: the fill snapshot and the probe (one step), ...
FLookupFrom(p, r) ==
    /\ ps' = [ps EXCEPT ![p] = [r EXCEPT !.pc = "FL_commit", !.snap = seq,
                                         !.fsnap = fm.seq,
                                         !.rdLink = bCur.fn,
                                         !.rdVer = bCur.f]]
    /\ UNCHANGED running
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>
\* ... then ResolveName's transaction: if F is absent, a negative dentry
\* (if D's guard allows); else RecordChild: F's row upserted, its
\* attributes recorded or unknown (ChildFilled), born dirty if new and
\* FillMarks says so (else, if F is held, atime-only and its guard touched,
\* cache::UpsertInode's MarkAtimeDirty), and the dentry if D's guard
\* allows.
FLCommit(p) ==
    /\ At(p, "FL_commit")
    /\ LET r == ps[p]
           dirOk == CanFill(r.snap)
           filled == ChildFilled(dirOk, CanFillF(r.fsnap))
           held == filled /\ fm.held > 0
           mark == IF FillMarks(~dbCur.fRow, dirOk) THEN "mut"
                   ELSE IF held THEN AtimeDirty(dbCur) ELSE dbCur.fDirty
       IN /\ IF ~r.rdLink
             THEN /\ IF dirOk THEN Commit([dbCur EXCEPT !.fDent = "absent"],
                                          FALSE)
                     ELSE UnchangedDB
                  /\ UNCHANGED fm
             ELSE /\ Commit([dbCur EXCEPT !.fRow = TRUE, !.fValid = filled,
                                          !.fAttr = IF filled THEN r.rdVer
                                                    ELSE 0,
                                          !.fDirty = mark,
                                          !.fDent = IF dirOk THEN "present"
                                                    ELSE @], FALSE)
                  /\ fm' = [fm EXCEPT !.seq = IF held THEN @ + 1 ELSE @,
                                      !.lost = IF filled THEN FALSE ELSE @]
          /\ FReply(p, r)
    /\ UnchangedBacking /\ UnchangedD /\ UNCHANGED <<servedWrong, stamp>>

(***************************************************************************)
(* A request arrives (fuse_ops.cc dispatching to DirCacheFS) and runs its *)
(* first step. With KernelDirLock, the kernel holds D's lock across       *)
(* lookups, readdirs and namespace mutations of D (i_rwsem, and FUSE's    *)
(* per-directory lock without FUSE_CAP_PARALLEL_DIROPS); not across a     *)
(* getattr or an fsync.                                                   *)
(***************************************************************************)

NewReq(kind, n, m, pc, lk, cont, locked) ==
    [IdleProc EXCEPT !.kind = kind, !.n = n, !.m = m, !.pc = pc, !.lk = lk,
                     !.cont = cont, !.locked = locked]

\* The kernel's lock on D is free (if the request needs it).
LockFree(locked) == locked => \A q \in Procs : ~ps[q].locked

\* Whether a request of this kind and these names may arrive now: always
\* (the litmus configurations put in a fixed program instead, step 12.8:
\* ArriveAllowed <- ScriptAllows in MClitmus.tla).
ArriveAllowed(kind, n, m) == TRUE
\* The flags a rename arrives with: none (the rename configurations add
\* RENAME_NOREPLACE and RENAME_EXCHANGE: RenameFlags <- AllRenameFlags).
RenameFlags == {"none"}
\* The sets of names D may start with (Init): any (a litmus configuration
\* fixes them: InitPresent <- ...).
InitPresent == SUBSET Names

Arrive(p) ==
    /\ ps[p].pc = "idle" /\ mode = "up" /\ running = None
    /\ \/ /\ "lookup" \in Requests /\ LockFree(KernelDirLock)
          /\ \E n \in Names :
               /\ ArriveAllowed("lookup", n, None)
               /\ LKFrom(p, NewReq("lookup", n, None, "LK", n, "Reply",
                                   KernelDirLock))
          /\ UNCHANGED muts
       \/ /\ "readdir" \in Requests /\ LockFree(KernelDirLock)
          /\ ArriveAllowed("readdir", None, None)
          /\ RDFrom(p, NewReq("readdir", None, None, "RD", None, None,
                              KernelDirLock))
          /\ UNCHANGED muts
       \/ /\ "readdirplus" \in Requests /\ LockFree(KernelDirLock)
          /\ ArriveAllowed("readdirplus", None, None)
          /\ RDFrom(p, NewReq("readdirplus", None, None, "RD", None, None,
                              KernelDirLock))
          /\ UNCHANGED muts
       \/ /\ "getattr" \in Requests
          /\ ArriveAllowed("getattr", None, None)
          /\ GAFrom(p, NewReq("getattr", None, None, None, None, None, FALSE))
          /\ UNCHANGED muts
       \/ /\ "create" \in Requests /\ LockFree(KernelDirLock)
          /\ muts < MaxMutations /\ muts' = muts + 1
          /\ \E n \in DNames :
               /\ ArriveAllowed("create", n, None)
               /\ C1From(p, NewReq("create", n, None, "C1", None, None,
                                   KernelDirLock))
       \/ /\ "linkcreate" \in Requests /\ LockFree(KernelDirLock)
          /\ muts < MaxMutations /\ muts' = muts + 1
          /\ \E n \in DNames :
               /\ ArriveAllowed("linkcreate", n, None)
               /\ C1From(p, NewReq("linkcreate", n, None, "C1", None, None,
                                   KernelDirLock))
       \/ /\ "unlink" \in Requests /\ LockFree(KernelDirLock)
          /\ muts < MaxMutations /\ muts' = muts + 1
          /\ \E n \in DNames :
               /\ ArriveAllowed("unlink", n, None)
               /\ LKFrom(p, [NewReq("unlink", n, None, "LK", n, "U1",
                                    KernelDirLock)
                                EXCEPT !.rsnap = ResolveSnapshot])
       \/ /\ "rename" \in Requests /\ LockFree(KernelDirLock)
          /\ muts < MaxMutations /\ muts' = muts + 1
          \* (P6-S7: within D, or between D and E; never within E.)
          /\ \E n, m \in Names, fl \in RenameFlags :
               /\ n # m /\ ~(n \in ENames /\ m \in ENames)
               /\ ArriveAllowed("rename", n, m)
               /\ LKFrom(p, [NewReq("rename", n, m, "LK", n, "R0",
                                    KernelDirLock)
                                EXCEPT !.rsnap = ResolveSnapshot, !.fl = fl])
       \/ /\ "attrchange" \in Requests /\ LockFree(KernelDirLock)
          /\ muts < MaxMutations /\ muts' = muts + 1
          /\ ArriveAllowed("attrchange", None, None)
          /\ A1From(p, NewReq("attrchange", None, None, "A1", None, None,
                              KernelDirLock))
       \* A rename of D within its parent: under the parent's lock, not D's.
       \* As an attribute change of D to the cache (cache::BeginRename's
       \* source), with no name of D.
       \/ /\ "drename" \in Requests
          /\ muts < MaxMutations /\ muts' = muts + 1
          /\ ArriveAllowed("drename", None, None)
          /\ A1From(p, NewReq("drename", None, None, "A1", None, None, FALSE))
       \/ /\ "sync" \in Requests /\ SyncDriven
          /\ ArriveAllowed("sync", None, None)
          /\ S1From(p, NewReq("sync", None, None, "S1", None, None, FALSE))
          /\ UNCHANGED muts
       \* Step 12.8: a write to the file n holds (not under D's lock), and
       \* the kernel's FSYNC of it; step 25.28b: its FSYNCDIR of D (neither
       \* under D's lock).
       \/ /\ "write" \in Requests
          /\ muts < MaxMutations /\ muts' = muts + 1
          /\ \E n \in DNames :
               /\ ArriveAllowed("write", n, None)
               /\ Syscall(p, NewReq("write", n, None, "W_sys", None, None,
                                    FALSE))
          /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards
          /\ UNCHANGED <<servedWrong, stamp>>
       \/ /\ "fsync" \in Requests
          /\ \E n \in DNames :
               /\ ArriveAllowed("fsync", n, None)
               /\ IF FsyncSyncPoint
                  THEN S1From(p, NewReq("fsync", n, None, "S1", None, None,
                                        FALSE))
                  ELSE FsyncFrom(p, NewReq("fsync", n, None, "F", None, None,
                                           FALSE))
          /\ UNCHANGED muts
       \/ /\ "fsyncdir" \in Requests
          /\ ArriveAllowed("fsyncdir", None, None)
          /\ FsyncFrom(p, NewReq("fsyncdir", None, None, "F", None, None,
                                 FALSE))
          /\ UNCHANGED muts
       \* F's requests by nodeid need F's row and F (step 23.11: the kernel
       \* holds a nodeid of F only once dcfs replied an entry for it).
       \/ /\ "fopen" \in Requests /\ fm.opens < Cardinality(Procs)
          /\ dbCur.fRow /\ bCur.fn
          /\ FOpen(p, NewReq("fopen", None, None, None, None, None, FALSE))
          /\ UNCHANGED muts
       \/ /\ "frelease" \in Requests /\ fm.opens > 0
          /\ FReleaseFrom(p, NewReq("frelease", None, None, None, None, None,
                                    FALSE))
          /\ UNCHANGED muts
       \/ /\ "fgetattr" \in Requests /\ dbCur.fRow /\ bCur.fn
          /\ FGetattrFrom(p, NewReq("fgetattr", None, None, None, None, None,
                                    FALSE))
          /\ UNCHANGED muts
       \/ /\ "fset" \in Requests /\ dbCur.fRow /\ bCur.fn
          /\ muts < MaxMutations /\ muts' = muts + 1
          /\ FSetFrom(p, NewReq("fset", None, None, None, None, None, FALSE))
       \* Step 23.11: the create and the lookup of F's name, in D (under D's
       \* lock).
       \/ /\ "fcreate" \in Requests /\ LockFree(KernelDirLock)
          /\ muts < MaxMutations /\ muts' = muts + 1
          /\ ArriveAllowed("fcreate", None, None)
          /\ FCreateFrom(p, NewReq("fcreate", None, None, None, None, None,
                                   KernelDirLock))
       \/ /\ "flookup" \in Requests /\ LockFree(KernelDirLock)
          /\ ArriveAllowed("flookup", None, None)
          /\ FLookupFrom(p, NewReq("flookup", None, None, None, None, None,
                                   KernelDirLock))
          /\ UNCHANGED muts
    /\ UNCHANGED <<mode, crashes>>

\* The request steps by name, each with the frame for the variables only
\* the daemon's lifecycle changes. (Listed one by one in Next so that a
\* counterexample names the step.)
F == UNCHANGED <<mode, muts, crashes>>
LookupStep(p)      == LK(p) /\ F
ResolveProbe(p)    == RNProbe(p) /\ F
ResolveCommit(p)   == RNCommit(p) /\ F
PopulateRead(p)    == PDRead(p) /\ F
PopulateCommit(p)  == PDCommit(p) /\ F
ReaddirStep(p)     == RD(p) /\ F
ReaddirplusStat(p) == Stat(p, "RDP_stat", "RDP_fill") /\ F
ReaddirplusFill(p) == RDPFill(p) /\ F
GetattrStat(p)     == Stat(p, "GA_stat", "GA_fill") /\ F
GetattrFill(p)     == FillAttrsAndReply(p, "GA_fill") /\ F
CreateSyscall(p)   == CSys(p) /\ F
CreateProbe(p)     == CProbe(p) /\ F
CreatePhase3(p)    == CRec(p) /\ F
CreateStat(p)      == Stat(p, "C_stat", "C_fill") /\ F
CreateFill(p)      == FillAttrsAndReply(p, "C_fill") /\ F
CreateFailed(p)    == Fail(p, "C_fail", ps[p].n, "Reply") /\ F
UnlinkPhase1(p)    == U1(p) /\ F
UnlinkSyscall(p)   == USys(p) /\ F
UnlinkPhase3(p)    == U3(p) /\ F
UnlinkStat(p)      == Stat(p, "U_stat", "U_fill") /\ F
UnlinkFill(p)      == FillAttrsAndReply(p, "U_fill") /\ F
UnlinkFailed(p)    == Fail(p, "U_fail", ps[p].n, "Reply") /\ F
RenameResolveDst(p) == R0(p) /\ F
RenamePhase1(p)    == R1(p) /\ F
RenameSyscall(p)   == RSys(p) /\ F
RenamePhase3(p)    == R3(p) /\ F
RenameStat(p)      == Stat(p, "R_stat", "R_fill") /\ F
RenameFill(p)      == RFill(p) /\ F
RenameStatE(p)     == REStat(p) /\ F
RenameFillE(p)     == REFill(p) /\ F
RenameFailed(p)    == Fail(p, "R_fail", ps[p].n, "R_fail2") /\ F
RenameFailed2(p)   == RFail2(p) /\ F
RenamePhase3Failed(p) == R3Failed(p) /\ F
RenameWait(p)      == Retry(p, "R_wait", "R0") /\ F
UnlinkWait(p)      == Retry(p, "U_wait", "U1") /\ F
AttrChangeSyscall(p) == ASys(p) /\ F
AttrChangePhase3(p) == A3(p) /\ F
AttrChangeStat(p)  == Stat(p, "A_stat", "A_fill") /\ F
AttrChangeFill(p)  == FillAttrsAndReply(p, "A_fill") /\ F
SyncClearDirty(p)  == S2(p) /\ F
WriteSyscall(p)    == WSys(p) /\ F
WriteReply(p)      == WReply(p) /\ F
FsyncReply(p)      == FsyncDurable(p) /\ F
FileReleaseStat(p) == FStat(p, "FR_stat", "FR_fill") /\ F
FileReleaseFill(p) == FRFill(p) /\ F
FileGetattrStat(p) == FStat(p, "FG_stat", "FG_fill") /\ F
FileGetattrFill(p) == FGFill(p) /\ F
FileRefreshStat(p) == FStat(p, "FG_rstat", "FG_rfill") /\ F
FileRefreshFill(p) == FGRFill(p) /\ F
FileSetSyscall(p)  == FSSys(p) /\ F
FileSetEnd(p)      == FSEnd(p) /\ F
FileSetStat(p)     == FStat(p, "FS_stat", "FS_fill") /\ F
FileSetFill(p)     == FSFill(p) /\ F
FileCreateSyscall(p) == FCSys(p) /\ F
FileCreateProbe(p) == FCProbe(p) /\ F
FileCreatePhase3(p) == FCRec(p) /\ F
FileCreateMark(p)  == FCMark(p) /\ F
FileCreateFailed(p) == FCFail(p) /\ F
FileCreatePhase3Failed(p) == FCRecFailed(p) /\ F
FileLookupCommit(p) == FLCommit(p) /\ F

-----------------------------------------------------------------------------
(* Crashes, startup recovery (backing::StartRun) and clean shutdown        *)
(* (backing::FinishRun).                                                   *)

\* The daemon's memory is gone: no request, no guard, no durable-set entry.
ResetMemory ==
    /\ seq' = 0 /\ inflight' = 0 /\ eseq' = 0 /\ durableD' = FALSE
    /\ ge' = NoE
    /\ running' = None
    /\ ps' = [p \in Procs |-> IdleProc]

\* A crash at any moment. A kernel crash or a power loss: each disk
\* independently keeps some of its unsynced writes, and that is now all
\* there is: the database a prefix of its commits, the backing filesystem
\* what its regime allows (BCrash; step 12.8). A daemon crash: the disks keep everything (both are in the
\* kernel's page cache), but nothing more is durable than before (step
\* 12.6b): a later power loss may still lose what was not synced, so the
\* crashed run's dirty rows must stay until a sync point.
\* F in memory is gone too (the kernel's opens with the mount). `lost`
\* records whether the crash left F's cached attributes, as recovery will
\* make them, behind the backing filesystem's: only a power loss may
\* (the cold open's dirty row was not durable yet, and the backing
\* filesystem kept the reads' access time), never a daemon crash.
\* (RecoverDirty forgets F's attributes if its row is dirty.)
FBehind(d, b) == d.fDirty = "no" /\ d.fValid /\ d.fAttr # b.f
PowerLoss ==
    /\ \E s \in dbOpts, t \in BCrash :
         /\ dbCur' = s /\ dbOpts' = {s}
         /\ bCur' = t /\ bSeq' = <<t>>
         /\ fm' = [NoF EXCEPT !.lost = fm.lost \/ FBehind(s, t)]
DaemonCrash ==
    /\ UNCHANGED <<bCur, bSeq, dbCur, dbOpts>>
    /\ fm' = [NoF EXCEPT !.lost = fm.lost]
\* This crash drops every lock the daemon held in one step; the kernel lets
\* go of them one at a time, in an order nothing promises. instance.tla
\* (step 12.30) has those steps, and shows that the start after the umount
\* helper has returned finds the cache database free.
Crash ==
    /\ mode # "down" /\ crashes < MaxCrashes
    /\ PowerLoss \/ DaemonCrash
    /\ mode' = "down" /\ crashes' = crashes + 1
    /\ ResetMemory
    /\ UNCHANGED <<servedWrong, stamp, muts>>

\* main.cc starts the daemon again, after taking its instance lock
\* (instance.tla's Start(R) takes it; HelperReturnedMeansFree says that
\* succeeds once the umount helper has returned).
Restart ==
    /\ mode = "down" /\ mode' = "recover"
    /\ UNCHANGED <<bCur, bSeq, dbCur, dbOpts, seq, inflight, eseq, durableD, ge,
                   fm, running, ps, servedWrong, stamp, muts, crashes>>

\* cache::RecoverDirty, one transaction at normal durability: for a dirty
\* D, forget every dentry of it and mark its listing incomplete (epoch
\* bump), mark its attributes unknown. As an image of what a recovery
\* makes of a crash state it is also not dirty (the code keeps the dirty
\* set until a sync point: Recover). (Recover
\* below adds what it does to dentries pointing at dirty children.) (StartRun
\* calls it whatever clean_shutdown says; with an empty dirty set it
\* changes nothing.)
\* F's row likewise, whatever its reason: its attributes unknown.
RecoverD(d) ==
    IF d.dirty
    THEN [d EXCEPT !.dent = [x \in Names |-> IF x \in ENames THEN d.dent[x]
                                            ELSE NoRow],
                   !.complete = FALSE,
                   !.epoch = d.epoch + 1, !.attrValid = FALSE, !.attr = 0,
                   !.dirty = FALSE, !.fDent = "unknown"]
    ELSE d
\* (Step 23.11: and every dentry pointing at a dirty F, its name in D,
\* becomes unknown.)
RecoverF(d) ==
    IF d.fDirty # "no"
    THEN [d EXCEPT !.fValid = FALSE, !.fAttr = 0, !.fDirty = "no",
                   !.fDent = IF @ = "present" THEN "unknown" ELSE @]
    ELSE d
\* (P6-S7: E's likewise, its own dirty row; its listing is never
\* complete.)
RecoverE(d) ==
    IF d.edirty
    THEN [d EXCEPT !.dent = [x \in Names |-> IF x \in ENames THEN NoRow
                                            ELSE d.dent[x]],
                   !.eattrValid = FALSE, !.eattr = 0, !.edirty = FALSE]
    ELSE d
RecoverDirty(d) == RecoverF(RecoverE(RecoverD(d)))

\* cache::RecoverDirty also makes unknown every dentry that points at a
\* dirty inode, wherever it is (the inode may have been renamed or
\* unlinked), even in a clean directory. Child objects are not in the
\* model's dirty set (README: abstractions), so recovery may make unknown
\* any of D's present dentries besides: those whose objects were dirty.
\* (Unknown is always safe; CrashSafe checks the least recovery forgets.)
\* RecoverForgetting(d, {}) = RecoverDirty(d): Recover's behaviours are a
\* superset of the old ones (more states reachable, none lost).
PresentNames(d) == {x \in Names : d.dent[x] \in Objs}
RecoverForgetting(d, forget) ==
    [RecoverDirty(d) EXCEPT
        !.dent = [x \in Names |-> IF x \in forget THEN Unknown
                                 ELSE RecoverDirty(d).dent[x]]]

\* The dirty set itself stays until a sync point (step 12.6b): the crashed
\* run's backing changes may not be durable yet, and the start still has to
\* probe its rows.
Recover ==
    /\ mode = "recover"
    /\ \E forget \in SUBSET PresentNames(RecoverDirty(dbCur)) :
         Commit([RecoverForgetting(dbCur, forget)
                    EXCEPT !.dirty = dbCur.dirty, !.fDirty = dbCur.fDirty,
                           !.edirty = dbCur.edirty],
                FALSE)
    /\ mode' = "start"
    /\ UNCHANGED <<bCur, bSeq, seq, inflight, eseq, durableD, ge, fm, running,
                   ps, servedWrong, stamp, muts, crashes>>

\* StartRun's last transaction, kSync: clean_shutdown = 0 (and the boot id).
\* Then backing::Startup's probe (ProbesDone).
StartRun ==
    /\ mode = "start"
    /\ Commit([dbCur EXCEPT !.clean = FALSE], TRUE)
    /\ mode' = "probe"
    /\ UNCHANGED <<bCur, bSeq, seq, inflight, eseq, durableD, ge, fm, running,
                   ps, servedWrong, stamp, muts, crashes>>

\* Not the code (known_bugs/recover_clears_dirty_first, and trace
\* validation's variant of it): RecoverDirty split into two transactions,
\* the first emptying the dirty set, the second forgetting what it was for.
\* A configuration puts it in with Recover <- RecoverClearsDirtyFirst and
\* Modes <- BugModes (the step between is mode "recover2").
BugModes == {"up", "down", "recover", "recover2", "start", "probe",
             "stop_sync", "stop_clear", "stop_ckpt", "stop_flag"}
RecoverClearsDirtyFirst ==
    \/ /\ mode = "recover" /\ dbCur.dirty
       /\ Commit([dbCur EXCEPT !.dirty = FALSE], FALSE)
       /\ mode' = "recover2"
       /\ UNCHANGED <<bCur, bSeq, seq, inflight, eseq, durableD, ge, fm,
                      running, ps, servedWrong, stamp, muts, crashes>>
    \/ /\ mode = "recover" /\ ~dbCur.dirty
       /\ mode' = "start"
       /\ UNCHANGED <<bCur, bSeq, dbCur, dbOpts, seq, inflight, eseq, durableD,
                      ge, fm, running, ps, servedWrong, stamp, muts, crashes>>
    \/ /\ mode = "recover2"
       /\ LET d == [dbCur EXCEPT !.dirty = TRUE] IN
            \E forget \in SUBSET PresentNames(RecoverDirty(d)) :
              Commit(RecoverForgetting(d, forget), FALSE)
       /\ mode' = "start"
       /\ UNCHANGED <<bCur, bSeq, seq, inflight, eseq, durableD, ge, fm,
                      running, ps, servedWrong, stamp, muts, crashes>>

\* backing::Startup, after InitRoot: the probe of the recovered rows
\* (ProbeRecoveredRows, not modelled for D) ends; the rows stay dirty until
\* a sync point. Then the daemon serves.
\* Step 23.11: for F, ProbeRecoveredRows is modelled: a row in the dirty
\* set for a mutation (ListDirty's mutations_only) whose object is gone
\* (open_by_handle_at's ESTALE) is deleted (and the dentries pointing at
\* it become unknown: the inode-delete trigger). In the code its dirty row
\* stays until a sync point (it has no foreign key) and covers nothing any
\* more; the model drops it with the row, since an F created again after
\* this stands for a new inode (in the code, a new row id whose dirty row
\* is its own: a sync point whose snapshot came before it keeps it).
ProbesDone ==
    /\ mode = "probe" /\ mode' = "up"
    /\ IF dbCur.fRow /\ dbCur.fDirty = "mut" /\ ~bCur.fn
       THEN Commit([dbCur EXCEPT !.fRow = FALSE, !.fValid = FALSE, !.fAttr = 0,
                                 !.fDirty = "no",
                                 !.fDent = IF @ = "present" THEN "unknown"
                                           ELSE @], FALSE)
       ELSE UnchangedDB
    /\ UNCHANGED <<bCur, bSeq, seq, inflight, eseq, durableD, ge, fm,
                   running, ps, servedWrong, stamp, muts, crashes>>

\* Not the code (known_bugs/recovery_clears_dirty): the start takes the
\* recovered rows out of the dirty set when its probe ends, with no syncfs
\* since the crashed run's backing changes (step 12.6b's first version). A
\* configuration puts it in with ProbesDone <- ProbesDoneClearing.
ProbesDoneClearing ==
    /\ mode = "probe"
    /\ Commit([dbCur EXCEPT !.dirty = FALSE], FALSE)
    /\ mode' = "up"
    /\ UNCHANGED <<bCur, bSeq, seq, inflight, eseq, durableD, ge, fm, running,
                   ps, servedWrong, stamp, muts, crashes>>

\* Unmount: the session loop has stopped, no request is in flight. (With F
\* still open, DirCacheFS::Destroy makes a last held fill of it and stops
\* counting it as open, so that the shutdown is clean; not modelled apart:
\* BeginShutdown waits for F's release. A read the kernel makes through F
\* after the daemon is gone is not seen: README "Limitations".)
BeginShutdown ==
    /\ mode = "up" /\ \A p \in Procs : ps[p].pc = "idle"
    /\ fm.held = 0
    /\ mode' = "stop_sync"
    /\ UNCHANGED <<bCur, bSeq, dbCur, dbOpts, seq, inflight, eseq, durableD, ge,
                   fm, running, ps, servedWrong, stamp, muts, crashes>>

\* FinishRun: a sync point (syncfs, then ClearDirty) ...
StopSync ==
    /\ mode = "stop_sync" /\ bSeq' = Syncfs /\ mode' = "stop_clear"
    /\ UNCHANGED <<bCur, dbCur, dbOpts, seq, inflight, eseq, durableD, ge, fm,
                   running, ps, servedWrong, stamp, muts, crashes>>

StopClear ==
    /\ mode = "stop_clear"
    /\ Commit([dbCur EXCEPT !.dirty = FALSE, !.fDirty = "no", !.edirty = FALSE],
              FALSE)
    /\ durableD' = FALSE /\ mode' = "stop_ckpt"
    /\ fm' = [fm EXCEPT !.durable = FALSE]
    /\ ge' = [ge EXCEPT !.durable = FALSE]
    /\ UNCHANGED <<bCur, bSeq, seq, inflight, eseq, running, ps, servedWrong,
                   stamp, muts, crashes>>

\* ... a TRUNCATE checkpoint (everything committed is now durable) ...
StopCkpt ==
    /\ mode = "stop_ckpt" /\ dbOpts' = {dbCur} /\ mode' = "stop_flag"
    /\ UNCHANGED <<bCur, bSeq, dbCur, seq, inflight, eseq, durableD, ge, fm,
                   running, ps, servedWrong, stamp, muts, crashes>>

\* ... and clean_shutdown = 1, kSync (the dirty set is empty: no writable
\* opens are modelled). The process exits.
StopFlag ==
    /\ mode = "stop_flag"
    /\ Commit([dbCur EXCEPT !.clean = TRUE], TRUE)
    /\ mode' = "down"
    /\ ResetMemory
    /\ fm' = [NoF EXCEPT !.lost = fm.lost]
    /\ UNCHANGED <<bCur, bSeq, servedWrong, stamp, muts, crashes>>

-----------------------------------------------------------------------------
(* The specification. *)

Init ==
    /\ \E present \in InitPresent :
         bCur = [names |-> [n \in Names |-> IF n \in present THEN InitObj(n)
                                            ELSE NoObj],
                 ver |-> 0, ever |-> 0, f |-> 0, fs |-> 0, fn |-> FInitExists,
                 data |-> InitData]
    /\ bSeq = <<bCur>>
    \* A new database: nothing cached (F's row, if F exists, with nothing
    \* known of it).
    /\ dbCur = [dent |-> [n \in Names |-> NoRow], complete |-> FALSE,
                epoch |-> 0, attrValid |-> FALSE, attr |-> 0, dirty |-> FALSE,
                clean |-> FALSE, fRow |-> FInitExists, fDent |-> "unknown",
                fValid |-> FALSE, fAttr |-> 0, fDirty |-> "no",
                eattrValid |-> FALSE, eattr |-> 0, edirty |-> FALSE]
    /\ dbOpts = {dbCur}
    /\ mode = "up"
    /\ seq = 0 /\ inflight = 0 /\ eseq = 0 /\ durableD = FALSE
    /\ running = None
    /\ ps = [p \in Procs |-> IdleProc]
    /\ servedWrong = FALSE
    /\ fm = NoF
    /\ stamp = NumNames + 1 /\ muts = 0 /\ crashes = 0
    /\ ge = NoE

\* A crash while serving, during startup recovery (Restart's steps up to
\* StartRun), or during a clean shutdown: Crash, split only so that TLC's
\* coverage shows each fires (step 12.6: a crash during recovery must be
\* reachable for RecoveryIdempotent to mean anything).
StopModes == {"stop_sync", "stop_clear", "stop_ckpt", "stop_flag"}
CrashServing == mode = "up" /\ Crash
CrashRecovering == mode \notin {"up", "down"} \cup StopModes /\ Crash
CrashStopping == mode \in StopModes /\ Crash

\* The steps of the request in slot p after its first (Arrive).
RequestStep(p) ==
    \/ LookupStep(p) \/ ResolveProbe(p) \/ ResolveCommit(p)
    \/ PopulateRead(p) \/ PopulateCommit(p)
    \/ ReaddirStep(p) \/ ReaddirplusStat(p) \/ ReaddirplusFill(p)
    \/ GetattrStat(p) \/ GetattrFill(p)
    \/ CreateSyscall(p) \/ CreateProbe(p) \/ CreatePhase3(p)
    \/ CreateStat(p) \/ CreateFill(p) \/ CreateFailed(p)
    \/ UnlinkPhase1(p) \/ UnlinkSyscall(p) \/ UnlinkPhase3(p)
    \/ UnlinkStat(p) \/ UnlinkFill(p) \/ UnlinkFailed(p)
    \/ RenameResolveDst(p) \/ RenamePhase1(p) \/ RenameSyscall(p)
    \/ RenamePhase3(p) \/ RenameStat(p) \/ RenameFill(p)
    \/ RenameStatE(p) \/ RenameFillE(p)
    \/ RenameFailed(p) \/ RenameFailed2(p) \/ RenamePhase3Failed(p)
    \/ RenameWait(p) \/ UnlinkWait(p)
    \/ AttrChangeSyscall(p) \/ AttrChangePhase3(p)
    \/ AttrChangeStat(p) \/ AttrChangeFill(p)
    \/ SyncClearDirty(p)
    \/ WriteSyscall(p) \/ WriteReply(p) \/ FsyncReply(p)
    \/ Interrupt(p)
    \/ FileReleaseStat(p) \/ FileReleaseFill(p)
    \/ FileGetattrStat(p) \/ FileGetattrFill(p)
    \/ FileRefreshStat(p) \/ FileRefreshFill(p)
    \/ FileSetSyscall(p) \/ FileSetEnd(p) \/ FileSetStat(p)
    \/ FileSetFill(p)
    \/ FileCreateSyscall(p) \/ FileCreateProbe(p) \/ FileCreatePhase3(p)
    \/ FileCreateMark(p) \/ FileCreateFailed(p) \/ FileLookupCommit(p)
    \/ FileCreatePhase3Failed(p)

Next ==
    \/ \E p \in Procs : Arrive(p) \/ RequestStep(p) \/ InterruptArrives(p)
    \/ FRead \/ AtimeExpiry \/ CacheDurable \/ Prune
    \/ CrashServing \/ CrashRecovering \/ CrashStopping
    \/ Restart \/ Recover \/ StartRun \/ ProbesDone
    \/ BeginShutdown \/ StopSync \/ StopClear \/ StopCkpt \/ StopFlag

\* Startup and shutdown steps are never postponed forever.
Fairness ==
    /\ WF_vars(Restart) /\ WF_vars(Recover) /\ WF_vars(StartRun)
    /\ WF_vars(ProbesDone)
    /\ WF_vars(StopSync) /\ WF_vars(StopClear) /\ WF_vars(StopCkpt)
    /\ WF_vars(StopFlag)

Spec == Init /\ [][Next]_vars /\ Fairness

\* Step 22.5: a request that can take a step is not postponed forever by
\* the others (weak fairness of each slot's own steps). The code gives
\* more: today the one thread serves a request to its reply before it
\* reads the next; under coroutines the loop resumes every ready one.
\* Only the liveness of interrupts needs it (FairSpec, in
\* MC_interrupt_liveness*.cfg and the known bugs of that liveness); the
\* other configurations keep Spec.
RequestFairness == \A p \in Procs : WF_vars(RequestStep(p))
FairSpec == Spec /\ RequestFairness

-----------------------------------------------------------------------------
(* Properties. *)

\* What the cache says about name n (or D's attributes) agrees with the
\* backing filesystem: unknown, or the truth.
NameOK(d, b, n) ==
    LET r == ReadState(d, n) IN
    \/ r = Unknown
    \/ r = Absent /\ b.names[n] = NoObj
    \/ r \in Objs /\ b.names[n] = r
AttrOK(d, b) == d.attrValid => d.attr = b.ver
\* E's attributes likewise (P6-S7).
EAttrOK(d, b) == d.eattrValid => d.eattr = b.ever
\* F's cached attributes are never ahead of the backing filesystem's: a
\* value it has had (stamps only grow, and a power loss takes the backing
\* filesystem back to an earlier one). Exactness is FileExact's.
\* Step 23.11: F's attributes are recorded valid only while F exists (a
\* row of a lost object is answered by nodeid: an NFS handle's
\* LOOKUP("."), a GETATTR), and never behind it but for the access time
\* (the ghost `fs`, from step 23.10); F's dentry in D likewise.
FileOK(d, b) ==
    d.fRow /\ d.fValid => b.fn /\ b.fs <= d.fAttr /\ d.fAttr <= b.f
FDentOK(d, b) ==
    /\ d.fDent = "present" => b.fn /\ d.fRow
    /\ d.fDent = "absent" => ~b.fn
Correct(d, b) ==
    /\ \A n \in Names : NameOK(d, b, n)
    /\ AttrOK(d, b) /\ EAttrOK(d, b) /\ FileOK(d, b) /\ FDentOK(d, b)

\* "No cache ahead (or behind)": while the daemon serves, everything the
\* cache could serve agrees with the backing filesystem right now --
\* including after any crash and recovery.
CacheNeverWrong == mode = "up" => Correct(dbCur, bCur)

\* Completeness never claims a name is absent that the backing filesystem
\* has. (Part of CacheNeverWrong; stated on its own as in the plan.)
CompleteNeverHides ==
    mode = "up" =>
        \A n \in DNames : (dbCur.complete /\ dbCur.dent[n] = NoRow)
                             => bCur.names[n] = NoObj

\* Every answer served from the cache matched the backing filesystem at the
\* moment it was served (see Serve).
ServedFromCacheIsCurrent == ~servedWrong

\* The tri-state rule: from a mutation's phase 1 until its phase 3 records
\* the outcome (or it fails), the records it changes read unknown.
MutatedNames(p) ==
    CASE ps[p].pc \in {"C_sys", "C_probe", "C_rec", "C_fail"} -> {ps[p].n}
      [] ps[p].pc \in {"U_sys", "U3", "U_fail"} -> {ps[p].n}
      [] ps[p].pc \in {"R_sys", "R3", "R_fail"} -> {ps[p].n, ps[p].m}
      [] OTHER -> {}
\* ... and an attribute change's: D's attributes, until its End.
AttrsMutated(p) == MutatedNames(p) # {} \/ ps[p].pc \in {"A_sys", "A3"}
\* ... and F's (step 23.11): its setattr's, F's attributes until its End;
\* its create's, F's name in D and D's attributes until its phase 3.
TriState ==
    mode = "up" =>
        \A p \in Procs :
            /\ AttrsMutated(p) =>
                 /\ \A n \in MutatedNames(p) : ReadState(dbCur, n) = Unknown
                 /\ ~dbCur.attrValid
                 \* (P6-S7: and E's, for a rename that names E.)
                 /\ MutatedNames(p) \cap ENames # {} => ~dbCur.eattrValid
            /\ ps[p].pc \in {"FS_sys", "FS_end"} => ~dbCur.fValid
            /\ ps[p].pc \in {"FC_sys", "FC_probe", "FC_rec", "FC_fail"} =>
                 dbCur.fDent = "unknown" /\ ~dbCur.attrValid

\* Whatever a crash leaves of the two disks right now, startup recovery
\* turns it into a correct cache. (Stronger than CacheNeverWrong after an
\* actual crash: it is checked in every state, for every possible crash;
\* of the backing filesystem, every state of the metadata the regime lets
\* a power loss leave: MetaCrash.)
CrashSafe == \A s \in dbOpts, t \in MetaCrash : Correct(RecoverDirty(s), t)

\* Recovery may crash and start again (FSCQ's crash condition for
\* recovery, step 12.6): while it runs (from a crash to ProbesDone),
\* every database state a crash may leave recovers to a correct cache,
\* whatever a crash left of the backing filesystem. It is CrashSafe in the
\* recovery modes, named for what a crash during recovery relies on: that
\* recovery's own commits never leave a state it cannot start from again
\* (known_bugs/recover_clears_dirty_first: one that empties the dirty set
\* first does).
RecoveryModes == Modes \ ({"up"} \cup StopModes)
RecoveryIdempotent ==
    mode \in RecoveryModes =>
        \A s \in dbOpts, t \in MetaCrash : Correct(RecoverDirty(s), t)

\* The fast path's premise: if Context::dirty.durable has D, every database
\* state a crash may leave has D dirty.
\* (Step 23.11: for F, or a crash state with no row of F: a born-dirty row
\* is durably dirty in that sense.)
DurableSetSound ==
    /\ durableD => \A s \in dbOpts : s.dirty
    /\ fm.durable => \A s \in dbOpts : ~s.fRow \/ s.fDirty = "mut"
    \* (P6-S7: and E.)
    /\ ge.durable => \A s \in dbOpts : s.edirty

\* clean_shutdown = 1 is only ever durable with an empty dirty set.
CleanMeansNoDirty ==
    \A s \in dbOpts : s.clean => ~s.dirty /\ s.fDirty = "no" /\ ~s.edirty

\* Step 23.8: while dcfs holds no descriptor for F, its cached attributes are
\* the backing filesystem's exactly (what a stat is served from), unless a
\* power loss left them behind (fm.lost: the cold open's dirty row had not
\* reached the disk, and the backing filesystem kept a read's access time),
\* until they are next recorded. A daemon crash never does.
FileExact ==
    (mode = "up" /\ fm.held = 0 /\ ~fm.lost) =>
        (dbCur.fValid => dbCur.fAttr = bCur.f)
\* The same without the power-loss exception: limitations/
\* atime_power_loss_while_open expects its counterexample.
FileExactStrict ==
    (mode = "up" /\ fm.held = 0) => (dbCur.fValid => dbCur.fAttr = bCur.f)

\* The fill guards are balanced: a mutation is in flight on D (inflight)
\* exactly while some request is between its phase 1 and its End
\* (Mutation::End releases it on every path, an interrupt's included).
GuardsBalanced ==
    /\ inflight = Cardinality({p \in Procs : ps[p].mseq # 0})
    \* F's guard (step 23.11: the audit's G17), its setattrs'.
    /\ fm.inflight = Cardinality({p \in Procs :
                                     ps[p].pc \in {"FS_sys", "FS_end"}})
    \* E's (P6-S7), the renames that name it.
    /\ ge.inflight = Cardinality({p \in Procs : ps[p].emseq # 0})

-----------------------------------------------------------------------------
(***************************************************************************)
(* Step 23.11: born dirty, and the dirty set's three conditions per inode  *)
(* (from step 23.10, re-expressed for D's row and F's).                     *)
(***************************************************************************)

\* F's create may still be lost: some state of the backing filesystem's
\* sequence since its last durable point has no F.
FCreateUnsynced == \E i \in 1..Len(bSeq) : ~bSeq[i].fn

\* The rule of step 23.11: no database state a crash may leave holds F's
\* row without its mark while F's create may still be lost.
BornDirty ==
    FCreateUnsynced => \A s \in dbOpts : s.fRow => s.fDirty = "mut"

\* Its consequence: whatever a crash leaves, a row of F whose object the
\* crash may have lost is in the dirty set for a mutation, so the start's
\* ProbeRecoveredRows (ListDirty's mutations_only) probes it and deletes
\* it.
LostRowProbed ==
    \A s \in dbOpts, t \in MetaCrash : s.fRow /\ ~t.fn => s.fDirty = "mut"

\* What each inode's mark covers of a backing state: D's, its entries, its
\* attributes and F's name; F's, its attributes but its access time, which
\* a mark at normal durability covers (AtimePartF); E's (P6-S7), its
\* entries and its attributes.
CoverPartD(b) == <<[x \in DNames |-> b.names[x]], b.ver, b.fn>>
CoverPartE(b) == <<[x \in ENames |-> b.names[x]], b.ever>>
CoverPartF(b) == b.fs
AtimePartF(b) == b.f

CrashStep == crashes' # crashes

\* (i) Every change of the backing filesystem a mark covers comes when every
\* database state a crash may leave has that inode dirty for a mutation
\* (F: or no row of F); an access time when F's mark is at least committed.
DirtyBeforeChange ==
    [][~CrashStep =>
         /\ CoverPartD(bCur') # CoverPartD(bCur) => \A s \in dbOpts : s.dirty
         /\ CoverPartE(bCur') # CoverPartE(bCur) =>
              \A s \in dbOpts : s.edirty
         /\ CoverPartF(bCur') # CoverPartF(bCur) =>
              \A s \in dbOpts : ~s.fRow \/ s.fDirty = "mut"
         /\ AtimePartF(bCur') # AtimePartF(bCur) =>
              ~dbCur.fRow \/ dbCur.fDirty # "no"
      ]_vars

\* (ii) A mark goes (or F's mutation mark becomes atime-only) only when
\* nothing it covers is unsynced and nothing of the inode is in flight;
\* F's whole mark only when its access time is synced too and F is not
\* open. (F's clauses while F has a row: the mark of a row the start's
\* probe deleted covers nothing, and a create of F after that is, in the
\* code, a new inode with a row of its own; the model reuses F.)
UnsyncedPart(part(_)) == \E i \in 1..Len(bSeq) : part(bSeq[i]) # part(bCur)
ClearOnlyAfterSync ==
    [][~CrashStep =>
         /\ dbCur.dirty /\ ~dbCur'.dirty =>
              ~UnsyncedPart(CoverPartD) /\ inflight = 0
         /\ dbCur.edirty /\ ~dbCur'.edirty =>
              ~UnsyncedPart(CoverPartE) /\ ge.inflight = 0
         /\ dbCur.fRow /\ dbCur.fDirty = "mut" /\ dbCur'.fDirty # "mut" =>
              ~UnsyncedPart(CoverPartF) /\ fm.inflight = 0
         /\ dbCur.fRow /\ dbCur.fDirty # "no" /\ dbCur'.fDirty = "no" =>
              /\ ~UnsyncedPart(CoverPartF) /\ ~UnsyncedPart(AtimePartF)
              /\ fm.inflight = 0 /\ fm.held = 0
      ]_vars

\* (iii) Recovery forgets everything a dirty inode's records hold: D's
\* names, F's name, D's attributes; F's attributes and its dentry; E's
\* names and attributes.
RecoveryForgetsDirty ==
    \A s \in dbOpts :
        LET r == RecoverDirty(s) IN
        /\ s.dirty => /\ \A n \in DNames : ReadState(r, n) = Unknown
                      /\ ~r.attrValid /\ r.fDent = "unknown"
        /\ s.fDirty # "no" => ~r.fValid /\ r.fDent # "present"
        /\ s.edirty => /\ \A n \in ENames : ReadState(r, n) = Unknown
                       /\ ~r.eattrValid

-----------------------------------------------------------------------------
(* Effect points (step 12.7, SibylFS's call, effect, return): each request *)
(* has at most one step at which what other requests see of D changes,    *)
(* and it is the backing syscall of a mutation; a fill's effect is on the  *)
(* cache only, at its commit, and changes nothing anyone sees. They are   *)
(* properties of steps ([][A]_vars), so TLC checks them on every           *)
(* transition: the observer reads D between any two steps.                *)

\* What another request would see of D now: each name's object (or NoObj)
\* and D's attributes, from the cache where it knows them, else from the
\* backing filesystem (the fill such a request would make).
Observed(d, b) ==
    [names |-> [n \in Names |->
                  LET r == ReadState(d, n) IN
                  IF r = Unknown THEN b.names[n]
                  ELSE IF r = Absent THEN NoObj ELSE r],
     ver |-> IF d.attrValid THEN d.attr ELSE b.ver,
     ever |-> IF d.eattrValid THEN d.eattr ELSE b.ever,
     \* F's name in D (step 23.11), likewise.
     fn |-> IF d.fDent = "unknown" THEN b.fn ELSE d.fDent = "present"]

\* Crash refinement (Yggdrasil's, the top property of step 12.8): whatever
\* a power loss leaves of the two disks, what dcfs serves of D once
\* recovery has run (each name and D's attributes, from the recovered
\* cache where it knows them, else from the backing filesystem; a file's
\* contents always from the backing file) is a state the backing
\* filesystem itself may be left in by that power loss, under the
\* regime: dcfs adds no crash outcome. It follows from CrashSafe (a
\* correct cache serves the backing's own state), so it is redundant but
\* not vacuous, and weaker: it would accept dcfs serving another state the
\* regime admits than the one the backing was actually left in, which
\* CrashSafe rules out. Stated for what it says. It covers D only: F's
\* cached attributes may be behind the backing filesystem's after a power
\* loss (FileOK, FileExact's `lost`; limitations/atime_power_loss_while_open).
CrashRefines ==
    LET m == MetaCrash
        dm == {DMeta(x) : x \in m}
    IN \A s \in dbOpts, t \in m : Observed(RecoverDirty(s), t) \in dm

\* What the cache knows: the names it answers without the backing
\* filesystem, and whether D's (and E's) attributes are valid.
Known(d) == [names |-> {n \in Names : ReadState(d, n) # Unknown},
             attrs |-> d.attrValid, eattrs |-> d.eattrValid]

\* The step is a mutation's backing syscall: the actions CSys, USys, RSys,
\* ASys (and a file's write, WSys, which changes nothing of D's)
\* themselves, not merely a step from their pc (another step from there,
\* such as an interrupt, is no effect point).
SyscallStep == \E p \in Procs :
                 \/ CreateSyscall(p) \/ UnlinkSyscall(p) \/ RenameSyscall(p)
                 \/ AttrChangeSyscall(p) \/ WriteSyscall(p)
                 \/ FileCreateSyscall(p)

\* The fills the trace validation adds outside any request slot (a child's
\* or parent's row, the root's attributes at InitRoot: Trace.tla's
\* GetattrWhole); none in the model itself. Trace.cfg overrides it.
OutOfSlotFill == FALSE

\* The step records what was read: a fill's commit (a resolve, a
\* population, an attribute fill) or a mutation's phase 3.
CommitStep ==
    \/ \E p \in Procs :
         \/ ResolveCommit(p) \/ PopulateCommit(p) \/ ReaddirplusFill(p)
         \/ GetattrFill(p) \/ CreatePhase3(p) \/ CreateFill(p)
         \/ UnlinkPhase3(p) \/ UnlinkFill(p) \/ RenamePhase3(p)
         \/ RenameFill(p) \/ RenameFillE(p) \/ AttrChangeFill(p)
    \/ OutOfSlotFill

Serving == mode = "up" /\ mode' = "up"

\* What other requests see of D changes only at a mutation's backing
\* syscall: never at its phase 1 or phase 3, never at a fill, never at a
\* step of a request that has no syscall (nor at an interrupt). Each
\* request reaches its syscall at most once, so it has at most one effect
\* point.
EffectAtSyscall ==
    [][(Serving /\ Observed(dbCur', bCur') # Observed(dbCur, bCur))
         => SyscallStep]_vars

\* ... and the backing filesystem changes only there (while serving; a
\* crash may undo unsynced changes, which is no request's effect).
\* (F's backing attributes change at its setattr's syscall and at the
\* kernel's reads, FRead: the effect points of those.)
BackingAtSyscall ==
    [][(Serving /\ bCur' # bCur)
         => SyscallStep \/ FRead \/ \E p \in Procs : FileSetSyscall(p)]_vars

\* The cache learns (a name it did not know, or D's attributes) only at a
\* commit of what a request read; that changes nothing anyone sees
\* (EffectAtSyscall).
CacheLearnsAtCommit ==
    [][(Serving /\ (Known(dbCur').names \ Known(dbCur).names # {}
                    \/ (Known(dbCur').attrs /\ ~Known(dbCur).attrs)
                    \/ (Known(dbCur').eattrs /\ ~Known(dbCur).eattrs)))
         => CommitStep]_vars

-----------------------------------------------------------------------------
(* Replies (step 12.7b, SibylFS's observation: call, effect, return).      *)
(* Every reply is one the backing filesystem gave: for a mutation that     *)
(* reached its syscall, the result of that syscall, its effect point       *)
(* (EffectAtSyscall); for an answer (a lookup's entry, a listing, D's      *)
(* attributes, an unlink's or rename's ENOENT from its resolve), what the  *)
(* backing filesystem answered at some instant between the request's call  *)
(* and its reply; EAGAIN and EINTR, which report that nothing happened,    *)
(* only from a request that had no effect (no syscall, or a failed one: a  *)
(* failed mutation whose re-resolve is interrupted replies EINTR, not its  *)
(* syscall's error, ReresolveAfterFailure). The instants are the backing   *)
(* states while the request was in flight: the one at its call, and each   *)
(* one a syscall made since (the backing changes at nothing else:          *)
(* BackingAtSyscall). An answer served from the cache is checked against   *)
(* the backing filesystem too, not against what the cache says: where the  *)
(* protocol lets the cache know an answer (CacheNeverWrong), that is the   *)
(* backing's answer at the instant it is served.                           *)

\* The answers a request (slot state r) has had from the backing filesystem
\* since its call: those it remembered (`win`) and those it has now.
Window(r) == r.win \cup BAns(r, bCur)

\* The kinds of answer a request of kind k replies (found and negative
\* entries are one kind): what its reply must carry, all of it.
QK(x) == IF x.k \in {"found", "neg"} THEN "entry" ELSE x.k
QueryKinds(k) ==
    CASE k \in {"lookup", "unlink", "rename"} -> {"entry"}
      [] k = "getattr" -> {"attr"}
      [] k = "readdir" -> {"list"}
      [] k = "readdirplus" -> {"list", "attr"}
      [] OTHER -> {}

\* The reply v of request r (its slot state at the step that replied) is
\* one the backing filesystem gave.
ReplyWitnessed(r, v) ==
    CASE r.kind \in FileKinds ->
           /\ v.a = {}
           /\ \/ v.e = IF r.eff = None THEN "ok" ELSE r.eff
              \* A create whose phase 3 failed replies EEXIST, which the
              \* backing filesystem answers at the reply (step 11.4).
              \/ r.kind = "fcreate" /\ r.eff = "ok" /\ v.e = "EEXIST"
                 /\ bCur.fn
              \* Interrupted before its syscall (step 22.5).
              \/ v.e = "EINTR" /\ r.eff = None
      [] v.e \in {"EAGAIN", "EINTR"} -> r.eff # "ok" /\ v.a = {}
      [] r.eff # None -> v.e = r.eff /\ v.a = {}
      [] r.kind \in SyncKinds -> v.e = "ok" /\ v.a = {}
      [] OTHER ->
           /\ v.a # {} /\ v.a \subseteq Window(r)
           /\ {QK(x) : x \in v.a} = QueryKinds(r.kind)
           /\ IF r.kind \in {"unlink", "rename"}
              THEN v.e = "ENOENT" /\ \A x \in v.a : x.k = "neg"
              ELSE v.e = "ok"

\* A request that arrived and replied in one step (an answer served from
\* the cache at once): its only instant is the current one.
ImmediateWitnessed(v) ==
    IF v.k \in FileKinds THEN v.e = "ok" /\ v.a = {}
    ELSE /\ v.e = "ok" /\ v.a # {} /\ \A x \in v.a : AnswerOK(x, bCur)
         /\ {QK(x) : x \in v.a} = QueryKinds(v.k)

\* Every reply is one the backing filesystem gave (above). A reply is the
\* step at which a slot becomes idle, or an idle slot flips `rb` (a request
\* that arrived and replied at once).
ReplyObservable ==
    [][\A p \in Procs :
         (Serving /\ ps'[p].pc = "idle"
                  /\ (ps[p].pc # "idle" \/ ps'[p].rb # ps[p].rb))
           => IF ps[p].pc = "idle" THEN ImmediateWitnessed(ps'[p].rep)
              ELSE ReplyWitnessed(ps[p], ps'[p].rep)]_vars

\* An FSYNC's or FSYNCDIR's reply comes after the cache's durable point: a
\* power loss after it loses no commit made before it (the inode rows an
\* NFS client's handles name among them). Checked in the configurations
\* with FSYNCs (MC_litmus_fsync_*.cfg).
FsyncedCacheDurable ==
    [][\A p \in Procs :
         (Serving /\ ps[p].pc = "Y_reply" /\ ps'[p].pc = "idle")
           => dbOpts' = {dbCur'}]_vars

\* An unlink's or rename's phase 1 does not verify: it writes nothing and
\* waits to resolve again (Phase1Refusal), or replies EAGAIN (ReplyEagain).
Refused(p) ==
    /\ Serving /\ ps[p].pc \in {"U1", "R1"}
    /\ \/ ps'[p].pc \in {"U_wait", "R_wait"}
       \/ ps'[p].pc = "idle" /\ ps'[p].rep.e = "EAGAIN"

\* Without the kernel's lock, only where a change of D's entries began or
\* ended since the request arrived, or is in flight: never for a guard
\* event of D that leaves its names as they were (an attribute change, a
\* rename of D, a prune). Checked in MC_nolock_small.cfg.
RefusedOnlyForAnOverlap ==
    [][\A p \in Procs :
         Refused(p) => (EntriesInFlight \/ eseq > ps[p].rsnap)]_vars

\* With the kernel's lock, an unlink or rename is never refused: what it
\* resolved is what its names hold at its phase 1, whatever else runs
\* (the request kinds that hold no lock of D among them: UnlockedDKinds,
\* the kernel's opens, releases and reads of F). So the code's phase 1
\* has nothing to verify. Checked in MC_small.cfg and MC_phase1.cfg;
\* known_bugs/phase1_reads_every_guard_event, the verification of every
\* guard event of D that the code had, violates it.
NotRefusedUnderTheLock ==
    [][KernelDirLock => \A p \in Procs : ~Refused(p)]_vars

\* No request of kind k replies EAGAIN, with the kernel's lock or without
\* it (docs/design.md, "waiting or ... retrying without bound"). On the
\* reply step: the VIEW forgets an idle slot's reply (IdleView), so an
\* invariant over it could miss one. (TLC finds the action of a property
\* only through definitions with no parameters: hence two properties.)
NotRefusedStep(k) ==
    \A p \in Procs :
      (Serving /\ ps[p].pc # "idle" /\ ps[p].kind = k /\ ps'[p].pc = "idle")
        => ps'[p].rep.e # "EAGAIN"
RenameNeverRefused == [][NotRefusedStep("rename")]_vars
UnlinkNeverRefused == [][NotRefusedStep("unlink")]_vars

-----------------------------------------------------------------------------
(* A rename is atomic (docs/plan/notes/p6-rename-tests-design-2026-10-31.md, *)
(* section 3.2). Each property is stated for rename by name, though a      *)
(* general one (EffectAtSyscall, ReplyObservable, CrashSafe) implies part  *)
(* of it, as CrashRefines is.                                              *)

\* What other requests see of D's names changes at a rename's syscall
\* exactly as the backing's renameat2 changes them (taken as one atomic
\* step, as given), and nothing on its failure; at any other step of an
\* in-flight rename, its two names change only at another request's
\* syscall. No partial rename is ever visible on top of the backing's:
\* dcfs's phase 1 marks and phase 3 writes expose none.
RenameObservedAtomic ==
    [][Serving =>
         LET o == Observed(dbCur, bCur).names
             o2 == Observed(dbCur', bCur').names
         IN \A p \in Procs :
              LET r == ps[p] IN
              /\ RenameSyscall(p) =>
                   o2 = IF ps'[p].eff = "ok"
                        THEN RenamedNames(o, r.n, r.m, r.fl) ELSE o
              /\ (r.kind = "rename" /\ r.pc # "idle" /\ ~SyscallStep)
                   => o2[r.n] = o[r.n] /\ o2[r.m] = o[r.m]]_vars

\* From a rename's failed syscall to its reply, what other requests see of
\* its two names is the backing's (which the failure left as they were),
\* and the reply is the syscall's error (EINTR if the re-resolve after it
\* is interrupted).
RenameErrorAtomic ==
    [][Serving =>
         \A p \in Procs :
           /\ (ps'[p].kind = "rename" /\ ps'[p].eff \notin {None, "ok"})
                => \A x \in {ps'[p].n, ps'[p].m} :
                     Observed(dbCur', bCur').names[x] = bCur'.names[x]
           /\ (ps[p].kind = "rename" /\ ps[p].eff \notin {None, "ok"}
               /\ ps'[p].pc = "idle")
                => ps'[p].rep.e \in {ps[p].eff, "EINTR"}]_vars

\* Whatever a power loss leaves of the two disks, what dcfs serves of D's
\* names once recovery has run is exactly what the backing was left with:
\* CrashRefines with equality on the names, not membership in the
\* regime's states (membership would accept the old pair served after
\* the backing kept the rename).
RenameCrashAtomic ==
    \A s \in dbOpts, t \in MetaCrash :
        Observed(RecoverDirty(s), t).names = t.names

(***************************************************************************)
(* The `..` of a moved directory (P6-S7; the design note's R10 and R12).   *)
(* dcfs answers a directory's `..` from the cache: cache::ParentOf is the  *)
(* directory holding the one present row that names it (a RET_CHECK: at    *)
(* most one), and only with none does it ask the backing filesystem        *)
(* (backing::ParentOf). So for every directory object X the backing        *)
(* filesystem names, the cache holds at most one present row of X, and     *)
(* that row is in the directory the backing filesystem has X in: while    *)
(* serving, and in what recovery makes of every state a crash may leave.   *)
(* It follows from CacheNeverWrong and CrashSafe (a present row is the     *)
(* backing's, and the backing names X once); stated for what it says, as   *)
(* CrashRefines is.                                                        *)
(***************************************************************************)
Rows(d, X) == {x \in Names : d.dent[x] = X}
BParent(b, X) == DirOf(CHOOSE x \in Names : b.names[x] = X)
DotDotOK(d, b) ==
    \A X \in DirObjs :
        (\E x \in Names : b.names[x] = X) =>
            /\ Cardinality(Rows(d, X)) <= 1
            /\ \A x \in Rows(d, X) : DirOf(x) = BParent(b, X)
DotDotFollows ==
    /\ mode = "up" => DotDotOK(dbCur, bCur)
    /\ \A s \in dbOpts, t \in MetaCrash : DotDotOK(RecoverDirty(s), t)

\* Every rename that arrives replies (under FairSpec; MaxMutations bounds
\* the renames that can make its phase 1 wait).
RenameReplies ==
    \A p \in Procs : ps[p].kind = "rename" ~> ps[p].pc = "idle"

\* Recovery always terminates: the daemon always gets back to serving.
RecoveryTerminates == (mode # "up") ~> (mode = "up")

-----------------------------------------------------------------------------
(* Timely interrupts (step 22.5; the Interrupt section above).            *)

\* The longest run of backing syscall steps with no interruption point
\* between them that a request of this kind can take after its interrupt
\* arrives (the Interrupt section above lists each run).
Run(kind) ==
    CASE kind = "create" -> 2
      [] kind \in {"linkcreate", "unlink", "rename", "attrchange", "drename",
                   "fcreate", "fset", "frelease", "readdirplus"} -> 1
      [] OTHER -> 0

\* The bound, counted in work: after its interrupt arrives, a request takes
\* at most Run(kind) more backing syscalls before it replies. The known
\* bugs: without the interruption point before a create's syscall the
\* create takes 3 (known_bugs/interruption_point_removed_create), without
\* an unlink's the unlink 2 (..._unlink). An interruption point with no
\* syscall step after it before the reply or the next one, PD_commit's,
\* is invisible to any count of the model's syscalls: in the code it is
\* the one between probe batches, which bounds a population's probes
\* (InterruptSweepTest in dcfs/dir_cache_fs_test.cc counts them).
InterruptBound == \A p \in Procs : ps[p].nsys <= Run(ps[p].kind)

\* ... and none before an interruption point it reaches: there the
\* interrupt is acted on at once, so a request that is at one with its
\* interrupt arrived has taken no backing syscall since.
InterruptPrompt ==
    \A p \in Procs : ps[p].intr /\ ps[p].pc \in InterruptPcs => ps[p].nsys = 0

\* No step from a pc of QuietPcs is counted, what CanArriveWhereItMatters
\* relies on (checked where the arrival is anywhere,
\* MC_interrupt_liveness.cfg). Not equal: a reply or a crash resets the
\* slot.
QuietStepsUncounted ==
    [][\A p \in Procs : ps[p].pc \in QuietPcs => ps'[p].nsys <= ps[p].nsys]_vars

\* An interrupted request eventually replies (or the daemon goes down with
\* it: a crash empties every slot). known_bugs/interrupt_not_replied.
InterruptedReplies == \A p \in Procs : ps[p].intr ~> ps[p].pc = "idle"

\* ... and one at an interruption point replies EINTR: the interruption
\* point acts on the interrupt, rather than going on to the syscall
\* (known_bugs/interrupt_ignored). Read from the reply ghost (`rep`),
\* unless the daemon went down first. At PD_commit, the code's checks
\* between probe batches only.
InterruptActedOn ==
    \A p \in Procs :
        (ps[p].intr /\ ps[p].pc \in InterruptPcs)
            ~> (ps[p].pc = "idle" /\ (ps[p].rep.e = "EINTR" \/ mode # "up"))
=============================================================================
