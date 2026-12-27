\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------------- MODULE dcfs_base ------------------------------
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
    Reorder,        \* "seq", "metaprefix", "ext4", "xfs" or "btrfs": which
                    \* states a power loss may leave of the writes since
                    \* the last durable point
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
FileKinds == {"fopen", "fopenw", "frelease", "fgetattr", "fset", "fcreate",
              "flookup", "fgetcap", "fsetcap", "fretire", "frelink", "fmap"}
\* ("fmap": writable mappings of F, row F3014: dcfs_atime.tla, "Writable
\* mappings"; no request slot's kind, as "fretire" is not.)
\* ("fretire" and "frelink": F becomes a removed object, its row gone while
\* the kernel still holds it, and a LINK gives it its row back:
\* dcfs_atime.tla, "Removed F and the relink". The configurations without
\* them never set fm.rm, and keep their state spaces.)
\* (Step 23.11: "fcreate", the create of F under its name in D, and
\* "flookup", a lookup of that name: "Born-dirty create" below.
\* "fopenw", a writable open of F: dcfs_atime.tla, "Writable opens".
\* "fgetcap", a GETXATTR of F's security.capability: dcfs_atime.tla,
\* "The capability xattr".)
\* F has the capability at the start, and its record changes, only in the
\* configurations that read it (CapModelled): the others keep their state
\* spaces.
CapModelled == "fgetcap" \in Requests
\* The requests that touch a file's data or make it durable (step 12.8): a
\* write to the file a name holds, through a writable open (passthrough),
\* the kernel's FSYNC of it, and its FSYNCDIR of D (step 25.28b). No record
\* of D's changes at any; they exist so that the backing filesystem's crash
\* regimes have data to reorder and barriers to reorder it against (the
\* litmus configurations, MClitmus.tla). Not in AllKinds: the
\* configurations without them keep their state spaces.
DataKinds == {"write", "fsync", "fsyncdir"}
\* Step 25.28f: the client's requests that clear the dirty set besides the
\* periodic sync point: its FUSE_SYNCFS ("syncfs", a syncfs(2) or sync(2)
\* on the mount), and the kernel's FSYNC of F ("ffsync"), which fsyncs F
\* and clears F's row alone (DirCacheFS::Syncfs, Fsync; dcfs_sync.tla).
\* Not in AllKinds: the configurations without them keep their state
\* spaces.
ClientSyncKinds == {"syncfs", "ffsync"}
\* The requests that sync: the periodic sync point ("sync"), and the
\* kernel's FSYNC of a file and FSYNCDIR of D, each the backing filesystem's
\* fsync and the cache's durable point (step 25.28b: sync points that run no
\* syncfs); and step 25.28f's ClientSyncKinds.
SyncKinds == {"sync", "fsync", "fsyncdir"} \cup ClientSyncKinds
\* The guard events of D that the kernel does not exclude by D's lock
\* (EntriesKinds below; NotRefusedUnderTheLock): "drename", a rename of D
\* itself within its parent (BeginRename marks D's attributes
\* unknown and is in flight on D; vfs_rename locks a moved directory only
\* when it changes parent), and "prune", the prune of the fill guards
\* (Touch of any other inode, at FillGuards::max_touched entries), which
\* raises the floor under every snapshot of D and F. Not in AllKinds: the
\* configurations without them keep their state spaces.
UnlockedDKinds == {"drename", "prune"}
\* "erename" (row F1513): a rename of E within its own parent, which
\* changes E's attributes (its ctime) and nothing of D's or E's names: to
\* E what "drename" is to D. It is the attribute change of E that no lock
\* excludes from a rename across D and E: that rename holds both parents'
\* locks (fs/namei.c:lock_rename), which a chmod, setxattr or flag set of E
\* takes too (fs/open.c:chmod_common, fs/xattr.c:vfs_setxattr,
\* fs/file_attr.c:vfs_fileattr_set), while a rename of E within its parent
\* does not lock E itself (fs/namei.c:vfs_rename's lock_old_subdir, false
\* when the parent does not change; Linux v7.3-rc7). Not in AllKinds: it
\* reaches nothing without ENames.
EKinds == {"erename"}
Regimes == {"seq", "metaprefix", "ext4", "xfs", "btrfs"}

ASSUME /\ LongNames \subseteq Names
       /\ Names # {} /\ IsFiniteSet(Names) /\ Names \cap {"F@D", "F#"} = {}
       /\ Procs # {} /\ IsFiniteSet(Procs)
       /\ Requests \subseteq AllKinds \cup FileKinds \cup DataKinds
                              \cup UnlockedDKinds \cup ClientSyncKinds
                              \cup EKinds
       /\ Reorder \in Regimes /\ DirFsyncPersistsFiles \in BOOLEAN
       \* A removed F keeps its name in the model (dcfs_atime.tla, "Removed
       \* F and the relink"), so nothing may create or look that name up.
       /\ "fretire" \in Requests => {"fcreate", "flookup"} \cap Requests = {}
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
(* alone (ResolveName). With ENames = {} (every configuration but *)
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
\* (P6-S7: `ever`, E's attributes, as `ver` is D's.) `fw` (step 25.28f),
\* the stamp of F's last write (0: none), a ghost that persists with F's
\* attributes: a write is still in the page cache while some state of the
\* sequence has an older one (FWritePending). `fc`, whether F has the
\* xattr security.capability: part of F's inode, so it persists with F's
\* attributes (dcfs_atime.tla, "The capability xattr").
BStates == [names : [Names -> Objs \cup {NoObj}], ver : 0..MaxStamp,
            ever : 0..MaxStamp,
            f : 0..MaxStamp, fs : 0..MaxStamp, fn : BOOLEAN,
            fw : 0..MaxStamp, fc : BOOLEAN, data : [Objs -> 0..MaxStamp]]
\* The contents objects start with: an initial object (o1..oN) has some
\* (its number), a created one none. Only the write requests change them.
InitData == [o \in Objs |-> IF \E i \in 1..NumNames : o = Obj(i)
                            THEN CHOOSE i \in 1..NumNames : o = Obj(i)
                            ELSE 0]
\* The metadata of a backing state: D's entries and attributes, and F's
\* attributes (what the cache's records describe; a crash state of the
\* metadata, MetaCrash, is one of these).
Meta(b) == [names |-> b.names, ver |-> b.ver, ever |-> b.ever, f |-> b.f,
            fs |-> b.fs, fn |-> b.fn, fw |-> b.fw, fc |-> b.fc]
\* D's part of it (what Observed reads): its entries, F's name with them
\* (and E's entries and attributes).
DMeta(m) == [names |-> m.names, ver |-> m.ver, ever |-> m.ever, fn |-> m.fn]
\* A cached dentry of F's name in D: present, absent, or unknown (no row).
FDentVals == {"present", "absent", "unknown"}
\* F's row in the `dirty` table: none, atime_only = 1, or a mutation's.
\* F3014: "store", an unseen store's (a written hold's late close on the
\* same boot: a mapping may have stored and punched holes since the last
\* sync point): recovery forgets F's attributes and security.capability,
\* as a mutation's row, and the row drives no sync point (HasWork).
FDirtyVals == {"no", "atime", "mut", "store"}
\* The rows whose recovery forgets F's security.capability.
CapForgetting(v) == v \in {"mut", "store"}
\* A state of the cache database, as far as D (and F) is concerned.
DBStates == [dent : [Names -> DentVals],  \* dentries rows (parent = D)
             complete : BOOLEAN,          \* directories.children_complete
             epoch : Nat,                 \* directories.epoch
             attrValid : BOOLEAN,         \* inodes.attrs_valid of D
             attr : 0..MaxStamp,          \* D's cached attributes (0 while
                                          \* unknown: the stale hint the code
                                          \* keeps is never served)
             attrBad : BOOLEAN,           \* ghost: D's attrs were recorded
                                          \* from a statx with a time that is
                                          \* no time (RecordAttrs; never, but
                                          \* in known_bugs/bad_time_recorded)
             dirty : BOOLEAN,             \* D is in the `dirty` table
             clean : BOOLEAN,             \* cache_state.clean_shutdown
             fRow : BOOLEAN,              \* F has a row in `inodes` (23.11)
             fDent : FDentVals,           \* F's dentry in D (23.11)
             fValid : BOOLEAN,            \* F's inodes.attrs_valid
             fAttr : 0..MaxStamp,         \* F's cached attributes (0 while
                                          \* unknown)
             fattrBad : BOOLEAN,          \* ghost: as attrBad, F's
             fDirty : FDirtyVals,         \* F's `dirty` row: none, or its
                                          \* atime_only reason
             fWritten : BOOLEAN,          \* F's row: a write since it was
                                          \* last cleared (25.28f)
             fCap : FDentVals,            \* F's security.capability row:
                                          \* present, absent or unknown
             fHeldMark : BOOLEAN,         \* F's held_inodes row: a cold
                                          \* read-only open made F's
                                          \* attributes unknown, and its
                                          \* last release has not recorded
             fKnown : SUBSET (0..MaxStamp), \* that row's copy of what F's
                                          \* attributes were current at
                                          \* the open (empty: unknown then)
             fWHold : BOOLEAN,            \* that row's kind: a written hold
                                          \* (F3014: from BeginWrites to the
                                          \* kernel's last FORGET), not an
                                          \* open's
             eattrValid : BOOLEAN,        \* E's inodes.attrs_valid (P6-S7)
             eattr : 0..MaxStamp,         \* E's cached attributes
             eattrBad : BOOLEAN,          \* ghost: as attrBad, E's
             edirty : BOOLEAN,            \* E is in the `dirty` table
             \* The objects whose dirty row this run carries from an orderly
             \* stop and has not touched since (dcfs_steps.tla,
             \* CarriedAcross; in the code, the row's `carried`).
             carried : SUBSET {"D", "E", "F"},
             \* ghost, of the state in dbOpts alone: a commit since, which a
             \* power loss would drop, marked F or had newer attributes of it
             \* (MarksF; dcfs.tla, AtimeMarkDropped). FALSE where F's row is
             \* dirty: nothing asks there, and the views fold what it would
             \* be computed from.
             later : BOOLEAN]

\* A mutation marks object `o`: its dirty row is no longer one carried
\* untouched. In the commit of its phase 1 (in the code, the insert into
\* `dirty` clears the row's `carried`), so before the backing changes. (An
\* open for reading does not: its held_inodes row, with the attributes
\* unknown, says all a start needs.)
\* known_bugs/carry_touched_row overrides it.
\* Models: dcfs/metadata_cache.cc InsertDirty
TouchRowCode(carried, o) == carried \ {o}
TouchRow(carried, o) == TouchRowCode(carried, o)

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
(* a full backing's ENOSPC, ...), which the model does not tell apart; and *)
(* "ENOSPC", a rename whose phase 1 a full cache database refused          *)
(* (Phase1CanFail). Every other errno of every                             *)
(* other request is one the model never replies; a trace with one is cut   *)
(* there (README, "Trace validation").                                     *)
Errnos == {"ok", "ENOENT", "EEXIST", "EAGAIN", "EINTR", "EREFUSED",
           "ENOTDIR", "EISDIR", "EIO", "ENOSPC"}
Rep(e, a) == [e |-> e, a |-> a, k |-> None]
NoRep == Rep(None, {})

Modes == {"up", "down", "recover", "start", "probe", "stop_ckpt",
          "stop_flag"}

-----------------------------------------------------------------------------
VARIABLES
    bCur,        \* the backing filesystem as the kernel sees it now
    bSeq,        \* the backing filesystem's states since its last durable
                 \* point, in order: bSeq[1] is durable, the last is bCur
                 \* (step 12.8; which states a power loss may leave of them
                 \* is the regime's: BCrash)
    dbCur,       \* the cache database as the daemon sees it now
    dbOpts,      \* the database state the next power loss leaves, as a
                 \* set of one: the last fsynced commit or a later one (a
                 \* prefix of the WAL). Each commit chooses: the new state,
                 \* or the one there was (CommitAfter). So each state a
                 \* power loss may leave is in the dbOpts of some behavior,
                 \* and no other is; a set of all of them told apart
                 \* histories with the same futures. Read it only
                 \* universally (\A s \in dbOpts); what asks of the other
                 \* states needs a ghost (`later`). MC_large/MC_nolock
                 \* leave CacheDurable out on that ground (MC.tla).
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
    ge,          \* E's FillGuards::touched[E], inflight[E], and E in
                 \* Context::dirty.durable (P6-S7; NoE)
    bStop        \* F1442: NoStop, or, once FS_IOC_SHUTDOWN stopped the
                 \* backing filesystem, the set of the one state its
                 \* remount will find (StopState; BackingStop, Remount in
                 \* dcfs_steps.tla)

vars == <<bCur, bSeq, dbCur, dbOpts, mode, seq, inflight, eseq, durableD,
          running, ps, servedWrong, fm, stamp, muts, crashes, ge, bStop>>

\* bStop's value while the backing filesystem runs (it was never stopped,
\* or was mounted again since). A set, so that TLC can compare it with a
\* stopped one.
NoStop == {}
\* Whether the backing filesystem is stopped: every backing call fails.
Stopped == bStop # NoStop
\* The state a remount of the stopped backing filesystem will find.
StopState == CHOOSE t \in bStop : TRUE
\* Whether a sync point over a stopped backing filesystem fails: always in
\* the code (dcfs/backing.cc:SyncfsMadeDurable; dcfs_steps.tla's
\* BackingStop). known_bugs/stopped_sync_clears overrides it.
StoppedSyncFails == TRUE
StopFailsSync == Stopped /\ StoppedSyncFails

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
\* file"), until the next record of them. `young` (step 25.28f), F has a
\* write or a setattr younger than the kernel's writeback horizon
\* (dcfs_sync.tla's clock, KernelWriteback; FALSE unless WritebackClock).
\* `clk`, a ghost of the reach witnesses (dcfs_sync.tla's ClockWitness;
\* "none" without it): the last of the kernel's writeback and the
\* periodic sync points since the run began. `writers`, how many of
\* `opens` are writable (Context::open_for_write holds F while it is above
\* 0; dcfs_atime.tla, "Writable opens"). The dead connection (russ,
\* 2026-12-19, "Ok to option 1"): `dlive`, how many of F's opens a dead
\* dcfs mount's holders still have (a stop or a daemon crash left them;
\* the kernel goes on reading and writing through them), and `dw`, how
\* many of those are writable: ghosts of the world, which dcfs sees only
\* as the dead connection's directory under /sys/fs/fuse/connections,
\* there while any of them is (dlive > 0). `dheld`, whether this run keeps
\* F's attributes unknown because its start found F's row marked open at
\* the crash (a held_inodes row or a mutation's) while a dead connection
\* lived (dcfs_steps.tla, Recover, DeadGone). `reboot`, whether the
\* machine rebooted (a power loss) since the last start's recovery (in the
\* code, the boot id, rewritten only at the start: a daemon crash during
\* recovery keeps it), which the start's late close reads (LateClose): it
\* records what the statx reports, clean, as any fill does. Something that
\* reads the backing directly between the boot and dcfs's start could
\* leave an access time in memory that this records clean; direct access
\* to the backing behind dcfs is outside the contract in every other state
\* too (Product's ruling, 2026-12-19). `newinst`, whether the backing
\* filesystem dcfs serves is another instance than the last start's (in
\* the code, the unique mount id of SOURCE's mount, rewritten only at the
\* start as the boot id is): the administrator's remount (Remount) makes
\* one; a power loss's reboot says as much through `reboot`. The start
\* reads it (StartTrusts). `rm`, whether F is a removed object
\* (DirCacheFS::removed_: F has no row, the kernel still holds it;
\* dcfs_atime.tla, "Removed F and the relink"); `nm`, whether that record
\* notes a name a relink whose record failed gave F (Removed::named);
\* `rt`, how many times this run retired F (the bound on retirements);
\* and two ghosts of the reach witnesses: `rlw`, a relink came with a
\* writer open, and `chg`, F was read or written after a relink.
\* Row F3014 (with "fmap" in Requests: Mapping, dcfs_atime.tla, "Writable
\* mappings"): `kh`, F is in DirCacheFS::written_ (a writable open of this
\* run, and the kernel's last FORGET of F has not come); `map`, a ghost of
\* the world: a shared writable mapping of F, made through this run's
\* mount, lives; `dmap`, one made through a dead mount lives (a stop or a
\* daemon crash left it; it keeps that mount's connection alive, as an
\* open does); `stale`, from a restart to its recovery, that
\* the start sees an earlier run's connection although nothing holds it
\* (dcfs_steps.tla, Restart). `rel` (the code's WrittenFiles::StoreFields),
\* the F the last writable release's statx read, plus one; 0, none was read
\* since F's last writable open. It is compared, never served.
NoF == [opens |-> 0, held |-> 0, seq |-> 0, inflight |-> 0,
         durable |-> FALSE, lost |-> FALSE, expired |-> FALSE,
         young |-> FALSE, clk |-> "none", writers |-> 0, dlive |-> 0,
         dw |-> 0, dheld |-> FALSE, reboot |-> FALSE, newinst |-> FALSE,
         rm |-> FALSE, nm |-> FALSE, rt |-> 0, rlw |-> FALSE, chg |-> FALSE,
         kh |-> FALSE, map |-> FALSE, dmap |-> FALSE, stale |-> FALSE,
         rel |-> 0]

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
\*
\* Step 25.28f: a sync point's `steps`, the backing steps it took
\* (SyncSteps), `fail`, those of them that failed, `fyoung`, whether
\* F's change was younger than the writeback horizon at BeginSync,
\* `ddirty`, whether D's row was in BeginSync's snapshot of the dirty set,
\* and `fwritten`, whether F's row had a write in it; an fset's `wr`,
\* whether it is a write (or a setattr).
\*
\* An fset's `capf`, whether its phase 1 forgot F's security.capability
\* (so its phase 3 reads it back), and `rdCap`, what an fset's phase 3 or
\* an fgetcap read of it (dcfs_atime.tla, "The capability xattr").
IdleProc == [pc |-> "idle", kind |-> None, n |-> None, m |-> None,
             locked |-> FALSE, lk |-> None, cont |-> None, res |-> NoRes,
             snap |-> 0, esnap |-> 0, rdObj |-> NoObj,
             rdList |-> [x \in Names |-> NoObj], rdVer |-> 0,
             mseq |-> 0, src |-> NoObj, dst |-> NoObj, fl |-> "none",
             rsnap |-> 0, attempts |-> 0,
             was |-> FALSE, eff |-> None, win |-> {}, rep |-> NoRep,
             rb |-> FALSE, fsnap |-> 0, fheld |-> FALSE, frel |-> 0,
             fdirty |-> FALSE, rdLink |-> FALSE, rdBad |-> FALSE,
             intr |-> FALSE,
             nsys |-> 0, emseq |-> 0, snapE |-> 0, steps |-> {},
             fail |-> {}, fyoung |-> FALSE, ddirty |-> FALSE,
             fwritten |-> FALSE, wr |-> FALSE, rdEVer |-> 0, rdEBad |-> FALSE,
             rdDVer |-> 0, rdDBad |-> FALSE, rdCap |-> FALSE, capf |-> FALSE,
             sc |-> FALSE, sstop |-> FALSE]

TypeOK ==
    /\ bCur \in BStates /\ bSeq \in Seq(BStates) /\ bSeq # <<>>
    /\ bSeq[Len(bSeq)] = bCur
    /\ dbCur \in DBStates /\ dbOpts \subseteq DBStates
    /\ \E s \in dbOpts : dbOpts = {s}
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
              durable : BOOLEAN, lost : BOOLEAN, expired : BOOLEAN,
              young : BOOLEAN, clk : {"none", "kw", "point", "ypoint"},
              writers : Nat, dlive : Nat, dw : Nat, dheld : BOOLEAN,
              reboot : BOOLEAN, newinst : BOOLEAN, rm : BOOLEAN,
              nm : BOOLEAN, rt : Nat,
              rlw : BOOLEAN, chg : BOOLEAN, kh : BOOLEAN, map : BOOLEAN,
              dmap : BOOLEAN, stale : BOOLEAN, rel : Nat]
    /\ fm.rm => ~dbCur.fRow
    /\ fm.opens <= fm.held /\ fm.writers <= fm.opens /\ fm.dw <= fm.dlive
    /\ stamp \in 1..(MaxStamp + 1) /\ muts \in 0..MaxMutations
    /\ crashes \in 0..MaxCrashes
    /\ ge \in [seq : Nat, inflight : Nat, durable : BOOLEAN]
    /\ \A t \in bStop : DOMAIN t = DOMAIN bCur /\ bStop = {t}

-----------------------------------------------------------------------------
(* Reading the cache: CachedLookup's three-way answer. *)

\* A name with no row is absent if the listing is complete, else unknown.
\* (D's listing: E's is never complete, P6-S7.)
ReadState(d, n) ==
    IF d.dent[n] = NoRow
    THEN (IF d.complete /\ n \notin ENames THEN Absent ELSE Unknown)
    ELSE d.dent[n]

\* IsDirComplete: complete, and no row is unknown.
DirListable(d) == d.complete /\ \A x \in DNames : d.dent[x] # Unknown

\* ListDir: the present rows.
Listing(d) == {x \in DNames : d.dent[x] \in Objs}

FoundOrNeg(n, o) ==
    IF o = NoObj THEN [NoRes EXCEPT !.k = "neg", !.name = n]
    ELSE [NoRes EXCEPT !.k = "found", !.name = n, !.o = o]
ListRes(s) == [NoRes EXCEPT !.k = "list", !.s = s]
\* Some names of a listing, with no word that there are no others (RDPartFrom).
PartRes(s) == [NoRes EXCEPT !.k = "part", !.s = s]
AttrRes(v) == [NoRes EXCEPT !.k = "attr", !.v = v]
\* A listing's name found gone after snapshot s, which has no record (JustGone).
GoneRes(n, s) == [NoRes EXCEPT !.k = "gone", !.name = n, !.v = s]

\* Whether answer r agrees with backing state b.
AnswerOK(r, b) ==
    CASE r.k = "found" -> b.names[r.name] = r.o
      [] r.k = "neg"   -> b.names[r.name] = NoObj
      [] r.k = "list"  -> r.s = {x \in DNames : b.names[x] # NoObj}
      [] r.k = "part"  -> r.s \subseteq {x \in DNames : b.names[x] # NoObj}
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
(* durability.tla's `failed`). Not modelled here: durability.tla has the   *)
(* failure, SQLite's autocheckpoint's included, and the run it poisons     *)
(* (`poisoned`, step 25.28d), which serves nothing more and ends with its  *)
(* cache renamed aside, so the next start makes a fresh one.               *)
(* cachefs_wal.tla checks this rule, with PowerLoss's, against SQLite's    *)
(* WAL on the cache filesystem (README.md, "The cache filesystem's WAL").  *)
\* A commit after the states `durable` (dbOpts, unless a durable point comes
\* first in the same step): a power loss drops it, and one of them stays, or
\* keeps it. The second choice is a durable point's too. Any commit may end in
\* SQLite's autocheckpoint, a durable point (dbOpts' = {new}): once the
\* WAL holds 1000 frames (sqliteLimit.h SQLITE_DEFAULT_WAL_AUTOCHECKPOINT),
\* the COMMIT's own step runs a PASSIVE checkpoint (sqlite3Step ->
\* doWalCallbacks -> sqlite3WalDefaultHook), which fsyncs the WAL before it
\* copies a frame (walCheckpoint), and dcfs has no reader to hold the copy
\* back. The model counts no frames, so any commit may be that one.
\* Whether the database state `s` has F's row marked, its attributes unknown
\* for a hold, or newer ones than `d` has.
MarksF(d, s) ==
    /\ s.fRow
    /\ \/ s.fDirty # "no"
       \/ (s.fHeldMark /\ ~s.fValid)
       \/ s.fValid /\ s.fAttr > d.fAttr
CommitAfter(durable, new, sync) ==
    /\ dbCur' = new
    /\ dbOpts' \in IF sync THEN {{new}}
                  ELSE {{new}} \cup
                       {{[d EXCEPT !.later =
                            @ \/ /\ d.fDirty = "no"
                                 /\ \E s \in durable \cup {new} : MarksF(d, s)]} :
                          d \in durable}
Commit(new, sync) == CommitAfter(dbOpts, new, sync)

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
(*                 against its entries, data against entries;             *)
(*   "xfs"         (step 25.28f) as "metaprefix": every metadata change is *)
(*                 a transaction in one ordered log (the CIL, forced in    *)
(*                 sequence order: xfs_log_force_seq), so a power loss     *)
(*                 leaves the metadata of one state of the sequence; data  *)
(*                 written back on its own, in any order;                  *)
(*   "btrfs"       (step 25.28f) as "metaprefix": a power loss leaves the  *)
(*                 last committed transaction, each a later state of the   *)
(*                 sequence than the one before (a transaction commits     *)
(*                 whole), with what a log tree adds of the inodes it      *)
(*                 logged (an fsync's: the barrier below); data as the    *)
(*                 commit or writeback left it.                            *)
(*                                                                         *)
(* A completed barrier makes what it orders durable: syncfs everything     *)
(* (Syncfs); an fsync less (FsyncOnly, what the kernel's FSYNC and         *)
(* FSYNCDIR pass through, step 25.28b); each step of a sync point what     *)
(* dcfs_sync.tla's table says (StepsPersist, step 25.28f). On "xfs" and    *)
(* "btrfs" an fsync of D makes durable more than D's own metadata (the log *)
(* force or the log tree carries earlier changes with it); the model does *)
(* not rely on that, and gives it D's alone.                               *)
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
             \/ bSeq[i].fc # bSeq[i-1].fc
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
           fn |-> bSeq[pos["F@D"]].fn, fw |-> bSeq[pos["F#"]].fw,
           fc |-> bSeq[pos["F#"]].fc] :
            pos \in NamePos, k \in 1..Len(bSeq), k2 \in EverOpts}
    ELSE {Meta(bSeq[k]) : k \in 1..Len(bSeq)}

\* The backing states a power loss may leave.
BCrash ==
    IF Reorder = "seq" THEN {bSeq[k] : k \in 1..Len(bSeq)}
    ELSE {[names |-> t.names, ver |-> t.ver, ever |-> t.ever, f |-> t.f,
           fs |-> t.fs, fn |-> t.fn, fw |-> t.fw, fc |-> t.fc, data |-> d] :
            t \in MetaCrash, d \in DataCrash}

\* syncfs(2): everything written is durable.
Syncfs == <<bCur>>

\* The sequence without repeated states (a barrier below can make two
\* neighbours equal; a crash may leave the same states either way).
Squash(s) ==
    LET keep == {i \in 1..Len(s) : i = 1 \/ s[i] # s[i - 1]}
        nth(j) == CHOOSE i \in keep : Cardinality({k \in keep : k <= i}) = j
    IN [j \in 1..Cardinality(keep) |-> s[nth(j)]]

\* A completed barrier that makes durable, kind by kind (step 25.28f), D's
\* metadata (its entries, its attributes and F's name in it: if `dm`),
\* E's (its entries and attributes: if `em`), F's attributes (if `fa`:
\* its size, its other metadata and its access time, together) and the
\* data of the files `objs`: every state of the sequence takes them from
\* bCur, so a power loss leaves them as they are now. Under "seq" a
\* completed barrier makes durable everything before it (the writes
\* persist in order, so a crash that keeps it keeps them all).
\* F's attributes go together: `f` and `fs` are stamps of F's whole
\* attributes (BStates), so a barrier that kept F's access time and not
\* its size would leave a state FileOK reads as current. A step that
\* persists one and not the other is given neither.
\* F's create is one transaction with D's entry naming F (ext4_create,
\* fs/ext4/namei.c:2808, one handle from ext4_new_inode_start_handle,
\* :2822, through ext4_add_nondir, :2830; xfs_create,
\* fs/xfs/xfs_inode.c:648, xfs_icreate, :721, and xfs_dir_create_child,
\* :734, in one xfs_trans_commit, :753; btrfs_create_common,
\* fs/btrfs/inode.c:6768, one handle, :6786, through
\* btrfs_create_new_inode's inode item, :6563, and btrfs_add_link, :6666;
\* Linux v6.18). A btrfs fsync of D (btrfs_sync_file, fs/btrfs/file.c:1558,
\* btrfs_log_dentry_safe, :1732) logs F with D's new entry: the entry's
\* transaction id sets log_new_dentries (process_dir_items_leaf,
\* fs/btrfs/tree-log.c:4127), and btrfs_log_inode_parent, :7457, then
\* calls log_new_dir_dentries, :7565, which logs each new entry's inode,
\* :5863, a regular file with LOG_INODE_EXISTS: its inode item with the
\* size last logged, the create's 0 if F was not (fill_inode_item, :4604),
\* and its other attributes as they are now, no older than the create's.
\* Arm C's commit persists the create's whole transaction. So the premise
\* covers every regime but "seq": a step that persists F's name persists
\* F no older than its create left it (`born`, the first state of the
\* sequence with F), so no state keeps F's name without F's attributes
\* (step 25.28f: a fill after D's fsync records them as durable). btrfs's
\* F may mix the create's size with later attributes; ForceKinds keeps
\* every state from `born` to bCur as a crash result, so FileOK rejects
\* such a mixed F only where it rejects `born` or bCur, and the model's
\* crash results cover btrfs's.
ForceKinds(dm, em, fa, objs) ==
    LET born == CHOOSE i \in 1..Len(bSeq) :
                  bSeq[i].fn /\ \A j \in 1..(i - 1) : ~bSeq[j].fn
        named(i) == dm /\ bCur.fn /\ ~bSeq[i].fn
    IN
    IF Reorder = "seq" THEN <<bCur>>
    ELSE Squash([i \in 1..Len(bSeq) |->
                  [names |-> [x \in Names |->
                                LET kept == IF x \in ENames THEN em ELSE dm
                                IN IF kept THEN bCur.names[x]
                                   ELSE bSeq[i].names[x]],
                   ver |-> IF dm THEN bCur.ver ELSE bSeq[i].ver,
                   ever |-> IF em THEN bCur.ever ELSE bSeq[i].ever,
                   f |-> IF fa THEN bCur.f
                         ELSE IF named(i) THEN bSeq[born].f ELSE bSeq[i].f,
                   fs |-> IF fa THEN bCur.fs
                          ELSE IF named(i) THEN bSeq[born].fs
                          ELSE bSeq[i].fs,
                   fn |-> IF dm THEN bCur.fn ELSE bSeq[i].fn,
                   fw |-> IF fa THEN bCur.fw
                          ELSE IF named(i) THEN bSeq[born].fw
                          ELSE bSeq[i].fw,
                   fc |-> IF fa THEN bCur.fc
                          ELSE IF named(i) THEN bSeq[born].fc
                          ELSE bSeq[i].fc,
                   data |-> [o \in Objs |-> IF o \in objs THEN bCur.data[o]
                                            ELSE bSeq[i].data[o]]]])
\* D's and E's metadata (if `meta`), F's attributes (if `fmeta`) and the
\* data of the files `objs` (the barrier before step 25.28f).
Force(meta, fmeta, objs) == ForceKinds(meta, meta, fmeta, objs)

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
\* syncfs (SyncBacking).
SyncBarrier(r) == Syncfs

\* The backing filesystem changes from bCur to b2: request r remembers the
\* answers its queries had until now and no longer have (ReplyObservable:
\* the answers its reply may carry are those, and the ones they have now).
Remember(r, b2) == [r EXCEPT !.win = r.win \cup (BAns(r, bCur) \ BAns(r, b2))]

(* The fill guard (CanFill) and mutation ownership                    *)
(* (Mutation::Owns), for D. Every phase 1 and every end of a         *)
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
(* changes D's entries, one of EntriesKinds (MarkUnknown of D: its  *)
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

\* The interruption points: the pcs whose step comes right after a
\* CheckInterrupted in the code. Only a population has any, between two parts
\* of the names and between two batches of probes (PD_commit stands for both):
\* what an interrupt ends is work that the request can do without. Nothing
\* else is: a wait on a local disk ends for no signal (F3068). A listing that
\* has an entry already may stop too, after the model's request has replied.
\* (Not the code: the pcs of BugInterruptAfterSyscall and the other two, where
\* a mutation ends with EINTR.)
InterruptPcs == {"PD_commit"}
\* Whether the request with slot state r is at one. A directory with no names
\* has none: its reading is at its end.
AtInterruptionPoint(r) ==
    r.pc \in InterruptPcs /\ \E x \in Names : r.rdList[x] # NoObj
\* Whether the interruption points see request r's interrupt: once it has
\* arrived (Interrupts::Interrupted). known_bugs/interrupt_ignored
\* overrides it.
Sees(r) == r.intr
\* The step from slot p's pc may run: unless it is an interruption point
\* that sees the request's interrupt, where Interrupt(p) is the only step
\* (step 22.5).
Proceeds(p) == ~(AtInterruptionPoint(ps[p]) /\ Sees(ps[p]))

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
\* More than InterruptBound allows (dcfs.tla: 6, a rename's Run or a
\* readdirplus's with two mutations beside it). More need not be told apart.
MostCounted == 7
\* The slot after a backing syscall step: one more since its interrupt
\* arrived, if it has (InterruptBound counts them). Every step that is a
\* backing syscall of the slot's goes through AfterSyscall or MutSyscall;
\* the three that are a request's first step (S1From's syncfs, FLookupFrom's
\* probe, FsyncFrom's fsync) come before any arrival can (InterruptArrives).
Counted(r) ==
    IF r.intr /\ r.nsys < MostCounted THEN [r EXCEPT !.nsys = @ + 1] ELSE r
\* Without the kernel's lock another request's mutation in flight may keep a
\* listing from recording what its syscall answered: that syscall is not
\* counted, for the other request is why it is made again (InterruptBound).
RecountedAt(r, recorded) ==
    IF /\ ~KernelDirLock /\ r.kind \in {"readdir", "readdirplus"}
       /\ ~recorded /\ r.nsys > 0
    THEN r.nsys - 1 ELSE r.nsys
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
(* LookupOrPopulate(D, r.lk), then continue at r.cont with the   *)
(* answer in `res`.                                                       *)
(***************************************************************************)

\* The cache lookup. A known answer is served from the cache; an unknown
\* name is resolved alone (ResolveName) if the listing is
\* complete, else the directory is listed (PopulateDirectory).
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

\* ResolveName: the fill snapshot (BeginFill, after OpenNode), and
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

\* The probe fails with EIO (a lookup's: the name is
\* unknown, not absent). Off unless a configuration overrides ProbeMayFail
\* (MC_probe_fail.cfg), so no other configuration's states change.
ProbeMayFail == FALSE
ProbeErr == "!"
RNProbeFails(p) ==
    /\ ProbeMayFail
    /\ At(p, "RN_probe") /\ ps[p].kind = "lookup"
    /\ AfterSyscall(p, [ps[p] EXCEPT !.pc = "RN_commit",
                                     !.snap = IF ps[p].lk \in ENames
                                              THEN ge.seq ELSE seq,
                                     !.rdObj = ProbeErr, !.eff = "EIO"])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>

\* Whether a failed probe is an error (the code: it records nothing and
\* the lookup replies EIO). known_bugs/probe_error_as_absent overrides it
\* with ErrorAsAbsent.
ProbeErrorSurfaces == TRUE
\* Not the code: a failed probe taken for ENOENT.
ErrorAsAbsent == FALSE
\* For the configurations: the override of ProbeMayFail.
ProbeCanFail == TRUE

\* A statx of D, E or F may report a time that is no time (rdBad): dcfs
\* warns, replies the raw value and records nothing of it. Off unless a
\* configuration overrides BadTimeMayBeChosen (MC_bad_time.cfg,
\* MC_bad_time_file.cfg, Trace.cfg, known_bugs/bad_time_recorded.cfg), so
\* no other configuration's states change.
BadTimeMayBeChosen == FALSE
\* Whether a fill may record what the request's statx read (r.rdVer,
\* r.rdBad): the attributes of a statx with a time that is no time are not
\* recorded, and the row's go unknown (UpdateAttr keeps the identity and
\* handle). BadTimeRecorded (false unless known_bugs/bad_time_recorded.cfg
\* or known_bugs/bad_time_recorded_file.cfg overrides it) records them.
BadTimeRecorded == FALSE
TimeRecordable(r) == ~r.rdBad \/ BadTimeRecorded
\* Row d with D's, E's or F's attributes as a fill commits them: what statx
\* read r reported if `ok` (the fill's guard and TimeRecordable), else
\* unknown. Every fill of D, E or F commits its row's attributes through
\* these, so the ghost (attrBad, eattrBad, fattrBad) says, whatever chose
\* `ok`, whether the row now holds the attributes of a statx whose time is
\* no time (NoBadTimeRow).
DAttrs(d, r, ok) ==
    [d EXCEPT !.attrValid = ok, !.attr = IF ok THEN r.rdVer ELSE 0,
              !.attrBad = ok /\ r.rdBad]
EAttrs(d, r, ok) ==
    [d EXCEPT !.eattrValid = ok, !.eattr = IF ok THEN r.rdVer ELSE 0,
              !.eattrBad = ok /\ r.rdBad]
\* F's row is never recorded current while dcfs holds a descriptor for F
\* (WriteAttrs keeps an inode of Context::open_files unknown: the kernel
\* may read it through passthrough, which moves its access time, or write
\* to it, at any moment; `held` counts every open, so `writers` too).
\* Unknown attributes hold no value here, so storing what a statx read
\* while keeping it unknown, as WriteAttrs does, is the same row as
\* storing nothing. FRecord is the record itself, for the last release,
\* which ends the hold before it records (DirCacheFS::Release). Nor while
\* F is in the written-file set (`kh`: a mapping may store unseen until
\* the kernel's last FORGET; MayStoreUnseen covers Context::written).
FRecord(d, r, ok) ==
    [d EXCEPT !.fValid = ok, !.fAttr = IF ok THEN r.rdVer ELSE 0,
              !.fattrBad = ok /\ r.rdBad]
FAttrs(d, r, ok) == FRecord(d, r, ok /\ fm.held = 0 /\ ~fm.dheld /\ ~fm.kh)
\* The row a fill of D's attributes writes.
DFillRow(r) == DAttrs(dbCur, r, TimeRecordable(r))
BadTimeChoices == IF BadTimeMayBeChosen THEN BOOLEAN ELSE {FALSE}
\* For the configurations: the overrides of BadTimeMayBeChosen and of
\* BadTimeRecorded.
BadTimeCanBeChosen == TRUE
BadTimeIsRecorded == TRUE

\* The record of an absence may fail (the cache's disk is full): the answer
\* needs none (AnswerUnrecorded). Off unless a configuration overrides it
\* (MC_fill_ends.cfg), so no other configuration's states change.
AbsenceMayGoUnrecorded == FALSE
\* For the configurations: the override of AbsenceMayGoUnrecorded.
AbsenceCanGoUnrecorded == TRUE

\* ResolveName: record the name (present or absent) if CanFill(D), and
\* answer from what the probe read either way.
RNCommit(p) ==
    /\ At(p, "RN_commit")
    /\ LET r == ps[p]
           n == r.lk
           failed == r.rdObj = ProbeErr
           o == IF failed THEN NoObj ELSE r.rdObj
       IN IF failed /\ ProbeErrorSurfaces
          THEN /\ Reply(p, r, Rep("EIO", {}))
               /\ UnchangedDB
          ELSE \E refused \in IF AbsenceMayGoUnrecorded /\ o = NoObj
                              THEN BOOLEAN ELSE {FALSE} :
               /\ IF CanFillAt(n, r.snap) /\ ~refused
                  THEN Commit([dbCur EXCEPT
                                 !.dent[n] = IF o = NoObj THEN Absent ELSE o],
                              FALSE)
                  ELSE UnchangedDB
               /\ Then(p, [r EXCEPT !.pc = r.cont,
                                    !.res = IF refused /\ r.cont = "RD"
                                            THEN GoneRes(n, r.snap)
                                            ELSE FoundOrNeg(n, o),
                                    !.lk = None, !.cont = None, !.snap = 0,
                                    !.nsys = RecountedAt(r, CanFillAt(n, r.snap)),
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
                           !.nsys = RecountedAt(r, ok),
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

\* The row of a listed name that was not probed. (known_bugs/
\* fill_ends_unprobed_absent overrides it with NoRowOfTheUnprobed.)
UnprobedRow == Unknown
\* Not the code: none, so the complete listing says that it is absent.
NoRowOfTheUnprobed == NoRow
\* The names a population read (request r's rdList).
NamesRead(r) == {x \in DNames : r.rdList[x] # NoObj}
\* Whether request r's population may be recorded.
FillRecords(r) == CanFill(r.snap) /\ dbCur.epoch = r.esnap
\* The cache after a population that ended early (F3068: an interrupt of its
\* request), the names s probed. In one commit, under the same guards: those
\* are recorded, each other listed name that has no row is unknown, and D is
\* complete, so that a name with no row is absent and each unknown one is
\* resolved alone.
EndedFill(r, s) ==
    [dbCur EXCEPT !.dent = [x \in Names |->
                      IF x \in ENames THEN dbCur.dent[x]
                      ELSE IF x \in s THEN r.rdList[x]
                      ELSE IF x \notin NamesRead(r) THEN NoRow
                      ELSE IF dbCur.dent[x] # NoRow THEN dbCur.dent[x]
                      ELSE UnprobedRow],
                  !.complete = TRUE]
\* The names it may have probed by then: any, but not all.
ProbedParts(r) == (SUBSET NamesRead(r)) \ {NamesRead(r)}
\* The request goes on with what there is: a readdir gives the known names, and
\* the name that a lookup or a mutation asked for is resolved alone if it was
\* not probed.
PDEndsFrom(p, r) ==
    /\ LET l == r.rdList
           ok == FillRecords(r)
           n == r.lk
           r2 == [r EXCEPT !.snap = 0, !.esnap = 0,
                           !.nsys = RecountedAt(r, ok),
                           !.rdList = [x \in Names |-> NoObj]]
           answered(res) == [r2 EXCEPT !.pc = r.cont, !.res = res,
                                       !.lk = None, !.cont = None]
       IN \E s \in ProbedParts(r) :
            LET new == EndedFill(r, s)
                state == IF ok THEN ReadState(new, n)
                         ELSE IF n \in NamesRead(r) \ s THEN Unknown
                         ELSE l[n]
                ans == FoundOrNeg(n, IF state \in Objs THEN state ELSE NoObj)
            IN /\ IF ok THEN Commit(new, FALSE) ELSE UnchangedDB
               /\ IF r.kind \in {"readdir", "readdirplus"}
                  THEN NoServe /\ Then(p, [r2 EXCEPT !.pc = "RD"])
                  ELSE IF state = Unknown
                  THEN NoServe /\ Syscall(p, [r2 EXCEPT !.pc = "RN_probe"])
                  ELSE /\ IF ok THEN Serve(ans) ELSE NoServe
                       /\ Then(p, answered(ans))
    /\ UnchangedBacking /\ UnchangedGuards /\ UNCHANGED stamp
\* Whether an interrupt came or not (with one: dcfs_interrupt.tla). Off unless a
\* configuration overrides FillMayEnd (MC_fill_ends.cfg).
FillMayEnd == FALSE
\* For the configurations: the override of FillMayEnd.
FillCanEnd == TRUE
PDEnds(p) == FillMayEnd /\ At(p, "PD_commit") /\ PDEndsFrom(p, ps[p])

LK(p) == At(p, "LK") /\ LKFrom(p, ps[p])

=============================================================================
