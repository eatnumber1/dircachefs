\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------------- MODULE dcfs_steps -----------------------------
EXTENDS dcfs_borndirty
(***************************************************************************)
(* A request arrives (fuse_dispatch.cc dispatching to DirCacheFS) and    *)
(* runs its first step. With KernelDirLock, the kernel holds D's lock     *)
(* across lookups, readdirs and namespace mutations of D (i_rwsem, and FUSE's *)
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
\* The flags a rename arrives with: none (the rename configurations
\* override RenameFlags: AllRenameFlags adds RENAME_NOREPLACE and
\* RENAME_EXCHANGE, PlainOrWhiteout adds RENAME_WHITEOUT).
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
       \/ /\ LockFree(KernelDirLock)
          /\ \E k \in Listings \cap Requests :
               /\ ArriveAllowed(k, None, None)
               /\ RDFrom(p, NewReq(k, None, None, "RD", None, None,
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
       \* As an attribute change of D to the cache (BeginRename's
       \* source), with no name of D.
       \/ /\ "drename" \in Requests
          /\ muts < MaxMutations /\ muts' = muts + 1
          /\ ArriveAllowed("drename", None, None)
          /\ A1From(p, NewReq("drename", None, None, "A1", None, None, FALSE))
       \* A rename of E within its parent (EKinds): under no lock of D's or
       \* E's.
       \/ /\ "erename" \in Requests /\ ENames # {}
          /\ muts < MaxMutations /\ muts' = muts + 1
          /\ ArriveAllowed("erename", None, None)
          /\ EA1From(p, NewReq("erename", None, None, "EA1", None, None,
                               FALSE))
       \/ /\ "sync" \in Requests /\ SyncDriven
          /\ ArriveAllowed("sync", None, None)
          /\ S1From(p, NewReq("sync", None, None, "S1", None, None, FALSE))
          /\ UNCHANGED muts
       \* Step 25.28f: a client's FUSE_SYNCFS, and its FSYNC of F (by
       \* nodeid: F's row and F, as fopen's), each a sync point.
       \/ /\ "syncfs" \in Requests
          /\ ArriveAllowed("syncfs", None, None)
          /\ S1From(p, NewReq("syncfs", None, None, "S1", None, None, FALSE))
          /\ UNCHANGED muts
       \/ /\ "ffsync" \in Requests /\ dbCur.fRow /\ bCur.fn
          /\ S1From(p, NewReq("ffsync", None, None, "S1", None, None, FALSE))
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
       \* holds a nodeid of F only once dcfs replied an entry for it). (The
       \* model's bound: at most one open of F per slot, a dead mount's
       \* still held ones counted, so that stops and starts do not pile
       \* dead opens up without end.)
       \* (Or of a removed F, through /proc/self/fd of a descriptor that
       \* holds it: dcfs_atime.tla, "Removed F and the relink".)
       \/ /\ "fopen" \in Requests /\ fm.opens + fm.dlive < Cardinality(Procs)
          /\ (dbCur.fRow \/ fm.rm) /\ bCur.fn
          /\ FOpen(p, NewReq("fopen", None, None, None, None, None, FALSE))
          /\ UNCHANGED muts
       \/ /\ "fopenw" \in Requests /\ fm.opens + fm.dlive < Cardinality(Procs)
          /\ (dbCur.fRow \/ fm.rm) /\ bCur.fn
          /\ FOpenW(p, NewReq("fopenw", None, None, None, None, None, FALSE))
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
       \/ /\ "fsetcap" \in Requests /\ dbCur.fRow /\ bCur.fn
          /\ muts < MaxMutations /\ muts' = muts + 1
          /\ FSetCapFrom(p, NewReq("fsetcap", None, None, None, None, None,
                                   FALSE))
       \/ /\ "fgetcap" \in Requests /\ dbCur.fRow /\ bCur.fn
          /\ FCapFrom(p, NewReq("fgetcap", None, None, None, None, None,
                                FALSE))
          /\ UNCHANGED muts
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
    /\ UNCHANGED <<mode, crashes, bStop>>

\* The request steps by name, each with the frame for the variables only
\* the daemon's lifecycle changes. (Listed one by one in Next so that a
\* counterexample names the step.)
F == UNCHANGED <<mode, muts, crashes, bStop>>
LookupStep(p)      == LK(p) /\ F
ResolveProbe(p)    == (RNProbe(p) \/ RNProbeFails(p)) /\ F
ResolveCommit(p)   == RNCommit(p) /\ F
PopulateRead(p)    == PDRead(p) /\ F
PopulateCommit(p)  == (PDCommit(p) \/ PDWaits(p)) /\ F
ReaddirStep(p)     == RD(p) /\ F
ReaddirplusStat(p) == Stat(p, "RDP_stat", "RDP_fill") /\ F
ReaddirplusFill(p) == RDPFill(p) /\ F
GetattrStat(p)     == Stat(p, "GA_stat", "GA_fill") /\ F
GetattrFill(p)     == FillAttrsAndReply(p, "GA_fill") /\ F
CreateSyscall(p)   == CSys(p) /\ F
CreateProbe(p)     == CProbe(p) /\ F
CreateDirStat(p)   == Stat(p, "C_dstat", "C_rec") /\ F
CreatePhase3(p)    == CRec(p) /\ F
\* ... split by Owns(D), so that the coverage reports pin that a phase 3
\* that owns nothing is taken (each mutation's alike).
CreatePhase3Owned(p) == CreatePhase3(p) /\ Owns(ps[p])
CreatePhase3NotOwned(p) == CreatePhase3(p) /\ ~Owns(ps[p])
CreatePhase3Failed(p) == CRecFailed(p) /\ F
CreateFailed(p)    == Fail(p, "C_fail", ps[p].n, "Reply") /\ F
UnlinkPhase1(p)    == U1(p) /\ F
UnlinkSyscall(p)   == USys(p) /\ F
UnlinkDirStat(p)   == Stat(p, "U_dstat", "U3") /\ F
UnlinkPhase3(p)    == U3(p) /\ F
UnlinkPhase3Owned(p) == UnlinkPhase3(p) /\ Owns(ps[p])
UnlinkPhase3NotOwned(p) == UnlinkPhase3(p) /\ ~Owns(ps[p])
UnlinkPhase3Failed(p) == U3Failed(p) /\ F
UnlinkFailed(p)    == Fail(p, "U_fail", ps[p].n, "Reply") /\ F
RenameResolveDst(p) == R0(p) /\ F
RenamePhase1(p)    == R1(p) /\ F
RenamePhase1Failed(p) == R1Failed(p) /\ F
RenameSyscall(p)   == RSys(p) /\ F
RenameDirStat(p)   ==
    Stat(p, "R_dstat", IF Cross(ps[p]) THEN "R_estat" ELSE "R3") /\ F
RenameDirStatE(p)  == REStatInPhase3(p) /\ F
RenamePhase3(p)    == R3(p) /\ F
RenamePhase3Owned(p) == RenamePhase3(p) /\ Owns(ps[p])
RenamePhase3NotOwned(p) == RenamePhase3(p) /\ ~Owns(ps[p])
RenameFailed(p)    == Fail(p, "R_fail", ps[p].n, "R_fail2") /\ F
RenameFailed2(p)   == RFail2(p) /\ F
RenamePhase3Failed(p) == R3Failed(p) /\ F
RenameWait(p)      == Retry(p, "R_wait", "R0") /\ F
UnlinkWait(p)      == Retry(p, "U_wait", "U1") /\ F
AttrChangeSyscall(p) == ASys(p) /\ F
AttrChangeDirStat(p) == Stat(p, "A_dstat", "A3") /\ F
EAttrChangeSyscall(p) == EASys(p) /\ F
EAttrChangeStat(p) == EAStat(p) /\ F
EAttrChangePhase3(p) == EA3(p) /\ F
AttrChangePhase3(p) == A3(p) /\ F
AttrChangePhase3Owned(p) == AttrChangePhase3(p) /\ Owns(ps[p])
AttrChangePhase3NotOwned(p) == AttrChangePhase3(p) /\ ~Owns(ps[p])
AttrChangePhase3Failed(p) == A3Failed(p) /\ F
SyncClearDirty(p)  == S2(p) /\ F
WriteSyscall(p)    == WSys(p) /\ F
WriteReply(p)      == WReply(p) /\ F
FsyncReply(p)      == FsyncDurable(p) /\ F
FileReleaseStat(p) == FRStat(p) /\ F
FileReleaseFill(p) == FRFill(p) /\ F
FileGetattrStat(p) == FStat(p, "FG_stat", "FG_fill") /\ F
FileGetattrFill(p) == FGFill(p) /\ F
FileRefreshStat(p) == FStat(p, "FG_rstat", "FG_rfill") /\ F
FileRefreshFill(p) == FGRFill(p) /\ F
FileWritingStat(p) == FStat(p, "FG_wstat", "FG_wfill") /\ F
FileWritingFill(p) == FGWFill(p) /\ F
FileSetSyscall(p)  == FSSys(p) /\ F
FileSetPhase3Stat(p) == FSPStat(p) /\ F
FileSetEnd(p)      == FSEnd(p) /\ F
FileCapStat(p)     == FXStat(p) /\ F
FileCapFill(p)     == FXFill(p) /\ F
FileCreateSyscall(p) == FCSys(p) /\ F
FileCreateProbe(p) == FCProbe(p) /\ F
FileCreateDirStat(p) == FCDStat(p) /\ F
FileCreatePhase3(p) == FCRec(p) /\ F
FileCreateMark(p)  == FCMark(p) /\ F
FileCreateFailed(p) == FCFail(p) /\ F
FileCreatePhase3Failed(p) == FCRecFailed(p) /\ F
FileLookupCommit(p) == FLCommit(p) /\ F

-----------------------------------------------------------------------------
(* Crashes, startup recovery (StartRun) and clean shutdown        *)
(* (FinishRun).                                                   *)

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
\* F's change is not young after either crash (step 25.28f): a power
\* loss leaves nothing of it unsynced, and a new run does not know its
\* age ("aged" then fsyncs F at its first point).
FBehind(d, b) == d.fDirty = "no" /\ d.fValid /\ d.fAttr # b.f
\* F1442: a stopped backing filesystem (BackingStop) wrote nothing since its
\* stop, so a power loss leaves it as the stop left it, and the reboot
\* mounts it again.
PowerLoss ==
    /\ \E s \in dbOpts, t \in (IF Stopped THEN bStop ELSE BCrash) :
         /\ dbCur' = [s EXCEPT !.later = FALSE] /\ dbOpts' = {dbCur'}
         /\ bCur' = t /\ bSeq' = <<t>>
         /\ fm' = [NoF EXCEPT !.lost = fm.lost \/ FBehind(s, t),
                              !.reboot = TRUE]
    /\ bStop' = NoStop
\* (The dead mount keeps every open of F, the kernel's files outliving
\* the daemon: dlive, dw.)
\* (And its mapping of F: `dmap`, F3014.)
DaemonCrash ==
    /\ UNCHANGED <<bCur, bSeq, dbCur, dbOpts, bStop>>
    /\ fm' = [NoF EXCEPT !.lost = fm.lost, !.dlive = fm.dlive + fm.opens,
                         !.dw = fm.dw + fm.writers, !.reboot = fm.reboot,
                         !.newinst = fm.newinst,
                         !.dmap = fm.dmap \/ fm.map]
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
\* F1442: a start over a backing filesystem still stopped (no Remount
\* first) counts against MaxCrashes, as the stop itself does: each such run
\* fails its sync points and exits unclean, and its start recovers the
\* dirty set again (D's epoch moves), so the bound keeps the behaviours
\* finite.
Restart ==
    /\ mode = "down" /\ mode' = "recover"
    /\ IF Stopped
       THEN crashes < MaxCrashes /\ crashes' = crashes + 1
       ELSE UNCHANGED crashes
    \* F3014 (with "fmap"): the start may still see an earlier run's
    \* connection with no holder left (`stale`: a dead mount left attached,
    \* or a start that races the umount syscall); it then only keeps F
    \* until its first look (DeadGone): an efficiency cost, which every
    \* invariant must allow.
    /\ \E stale \in IF Mapping THEN BOOLEAN ELSE {FALSE} :
         fm' = [fm EXCEPT !.stale = stale]
    /\ UNCHANGED <<bCur, bSeq, dbCur, dbOpts, seq, inflight, eseq, durableD, ge,
                   running, ps, servedWrong, stamp, muts, bStop>>

\* RecoverDirty, one transaction at normal durability: for a dirty
\* D, make every dentry of it unknown, the row kept for its number (listing.tla,
\* Recover), and mark its listing incomplete (epoch bump, if it was complete),
\* mark its attributes unknown. As an image of what a recovery
\* makes of a crash state it is also not dirty (the code keeps the dirty
\* set until a sync point: Recover). (Recover
\* below adds what it does to dentries pointing at dirty children.) (StartRun
\* calls it whatever clean_shutdown says; with an empty dirty set it
\* changes nothing.)
\* F's row likewise, whatever its reason: its attributes unknown.
\* (known_bugs/recovery_keeps_listed overrides UnknownIfRow with
\* UnknownUnlessListed.)
UnknownIfRow(v) == IF v = NoRow THEN NoRow ELSE Unknown
\* Not the code: a listed name stays so, though a crash may have undone the
\* change that it is of.
UnknownUnlessListed(v) == IF v \in {NoRow, Listed} THEN v ELSE Unknown
RecoverD(d) ==
    IF d.dirty
    THEN [d EXCEPT !.dent = [x \in Names |-> IF x \in ENames THEN d.dent[x]
                                            ELSE UnknownIfRow(d.dent[x])],
                   !.complete = FALSE,
                   !.epoch = d.epoch + (IF d.complete THEN 1 ELSE 0),
                   !.attrValid = FALSE, !.attr = 0,
                   !.dirty = FALSE, !.fDent = "unknown"]
    ELSE d
\* (Step 23.11: and every dentry pointing at an F dirty for a mutation, its
\* name in D, becomes unknown: kSqlRecoverResetDentriesUnknown. An access
\* time's row and an unseen store's keep the name, which neither changed.
\* RecoveredNameUnreached is the witness.)
\* (And F's xattrs, its security.capability, for a mutation's row:
\* RecoverDirty's kSqlRecoverResetXattrs, rows whose reason is 'mutation'; an
\* unseen store's forgets the capability alone, CapForgetting.)
RecoverF(d) ==
    IF d.fDirty # "no"
    THEN [d EXCEPT !.fValid = FALSE, !.fAttr = 0, !.fDirty = "no",
                   !.fWritten = FALSE,
                   !.fDent = IF d.fDirty = "mut" /\ @ = "present"
                             THEN "unknown" ELSE @,
                   !.fCap = IF CapForgetting(d.fDirty) THEN "unknown" ELSE @]
    ELSE d
\* (P6-S7: E's likewise, its own dirty row; its listing is never
\* complete.)
RecoverE(d) ==
    IF d.edirty
    THEN [d EXCEPT !.dent = [x \in Names |-> IF x \in ENames
                                            THEN UnknownIfRow(d.dent[x])
                                            ELSE d.dent[x]],
                   !.eattrValid = FALSE, !.eattr = 0, !.edirty = FALSE]
    ELSE d
RecoverDirty(d) == RecoverF(RecoverE(RecoverD(d)))

\* RecoverDirty also makes unknown every dentry that points at a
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
\* probe its rows. RecoverMore is what else the start does to the database
\* it commits: nothing in the code; spinup.tla's configurations put in
\* another recovery's (RecoverMore <- ForgetAtimes). An operator of its
\* own, not an argument of Recover, so that TLC's coverage still names the
\* action Recover.
RecoverMore(d) == d
\* The late close (russ, 2026-12-19: "reconstruct as much state as
\* possible after a crash"). A held_inodes row of F (fHeldMark) is a hold
\* whose last release never came. Once every open of the crashed run has
\* ended (no dead connection: at the start, or at DeadGone), dcfs delivers
\* that close itself. After a daemon crash (the same boot): a statx of F
\* by handle (the backing as it is now, still with its unwritten access
\* times) and the last release's record (dcfs_atime.tla: CloseRow,
\* CloseClean): clean if it is what the open found current, else with the
\* row dirty, atime only. After a power loss (the machine has rebooted
\* since: `reboot`, in the code the boot id) no statx: the hold ends and
\* F's attributes stay unknown, the row as dirty as it was: every access
\* time the backing has is durable, so the row needs no mark, and F's first
\* fill (the code's: the start's re-read, a getattr here) records what the
\* backing durably has (its first read
\* comes after a cold open, which writes the held row first). A row dirty
\* for a mutation is the recovery's own (RecoverDirty leaves it unknown, a sync
\* point clears it; a writer's hold left at a stop makes the stop
\* unclean, StopFlag), and an F with no link left has nothing to record (its
\* statx by handle fails); the late close only ends their hold.
\* LateCloseIsAClose (dcfs.tla) checks it; known_bugs/
\* recovery_skips_late_close takes it away.
\* F3014: a written hold's close reads nothing, F's attributes and its
\* capability being unknown already (WrittenUnknown). On the same boot it
\* marks the row an unseen store's ("store"): a mapping's stores and
\* punches since the last sync point may not be on the disk yet, so a
\* later fill's record must not outlive a power loss that drops them
\* (ClearedMeansSynced; known_bugs/written_close_unmarked). The mark drives
\* no sync point (HasWork); any sync point clears it. After a power loss
\* everything the backing has is durable, and the hold only ends. (The
\* mark leaves the clean flag alone: a start that trusts carries a dirty
\* row, so one that crashes right after this commit is trusted again.)
\* Models: dcfs/backing.cc CloseWrittenHolds
WrittenCloseCode(d) ==
    EndHeld(IF fm.reboot THEN d
            ELSE [d EXCEPT !.fDirty = IF @ \in {"no", "atime"} THEN "store"
                                      ELSE @,
                           !.fWritten = TRUE])
WrittenClose(d) == WrittenCloseCode(d)
LateCloseCode(d) ==
    IF ~dbCur.fRow \/ ~dbCur.fHeldMark THEN d
    ELSE IF dbCur.fDirty = "mut" \/ ~bCur.fn THEN EndHeld(d)
    ELSE IF dbCur.fWHold THEN WrittenClose(d)
    \* After a power loss: no statx, the attributes unknown, no mark.
    ELSE IF fm.reboot
    THEN EndHeld([d EXCEPT !.fValid = FALSE, !.fAttr = 0, !.fattrBad = FALSE])
    ELSE IF CloseClean(dbCur, bCur.f)
    THEN CloseRow(d, bCur.f, TRUE, TRUE)
    \* A mark after a clean shutdown (a hold a dead mount kept through it)
    \* is a dirty row: the database stops saying clean in the same commit.
    ELSE [CloseRow(d, bCur.f, TRUE, FALSE) EXCEPT !.clean = FALSE]
LateClose(d) == LateCloseCode(d)
\* A running dcfs always sees its cache's dead connections: it mounts
\* fusectl for itself, detached, at its start, and refuses to start if
\* that fails (russ, 2026-12-19); the connections' directories are there
\* while any of a dead mount's opens or mappings is (fm.dlive > 0,
\* fm.dmap: kernel_facts_fusectl_test's kMapping). The kernel's chain for
\* a mapping: its vma's file is the passthrough backing file, which holds
\* the FUSE path it was opened by (fs/file_table.c, struct backing_file's
\* user_path, put only in file_free), so the dead mount and its superblock
\* stay, and fusectl's directory goes only at that superblock's kill
\* (fs/fuse/inode.c: fuse_kill_sb_anon, fuse_conn_destroy's
\* fuse_ctl_remove_conn; Linux v6.12).
\* (`stale`: or it only seems to, at the start: Restart.) The start's one
\* question for F3014's written holds too.
DeadConnectionMayLive == fm.dlive > 0 \/ fm.dmap \/ fm.stale
\* F's row says F was open at the crash: a held_inodes row (a read-only
\* hold), or a mutation's row (a writable open's phase 1, kept dirty while
\* it lasts: SyncKeepsWriting; or another mutation's, which keeping F
\* unknown too costs only its records).
OpenAtCrash(d) == d.fRow /\ (d.fHeldMark \/ d.fDirty = "mut")
\* The start's record of F while a dead connection lives: a mutation's row
\* (committed durably, Recover) with its held_inodes row and no copy (the
\* copy means nothing once the row is a mutation's), the capability
\* forgotten unless held absent. known_bugs/dead_open_unmarked overrides it.
\* (F3014: an open's hold, not a written hold, whatever the row was: this
\* run's written-file set is empty; known_bugs/dead_open_keeps_written_kind
\* keeps the kind.)
\* (Row F3025: with the written bit: the dead holders' writes and stores,
\* which no request shows, are what the row stands for, and a commit on arm
\* C persists none of them. known_bugs/sync_dead_open_no_bit takes it away.)
\* Models: dcfs/metadata_cache.cc RecoverDirty
DeadOpenRowCode(r) ==
    [r EXCEPT !.fHeldMark = TRUE, !.fKnown = {}, !.fDirty = "mut",
              !.fWritten = TRUE,
              !.fCap = CapPhase1(@), !.clean = FALSE, !.fWHold = FALSE]
DeadOpenRow(r) == DeadOpenRowCode(r)
DeadOpen == OpenAtCrash(dbCur) /\ DeadConnectionMayLive
\* The start (option 1, russ, 2026-12-19): if F was open at the crash and
\* a dead connection of this cache may still live (DeadOpen), a dead
\* holder may write: F's row is a mutation's from then on, committed
\* durably, with its capability forgotten unless held absent (as the
\* adoption of a writable open used to do), and F's attributes stay
\* unknown, no sync point clears F's row, and nothing records them
\* (`dheld`) until DeadGone; the start writes F's held_inodes row if it
\* had none (a writer's), so that a later clear of the mutation's row
\* (a sync point's) leaves the next start the same knowledge.
\* Else the late close now.
\* First the start's TRUNCATE checkpoint (Migrate, before anything
\* commits), a durable point: every frame the start then commits is of a
\* new WAL generation, so none can repeat the bytes of a commit a power
\* loss dropped (cachefs_wal.tla's OpenRestart and Started;
\* known_bugs/cachefs_wal_no_ckpt_at_open). A crash before it is a crash
\* in mode "recover" before this step, with dbOpts as it was.
\* The stop makes no sync (russ, 2026-12-22: "avoiding spinups during
\* shutdown"; and "Ok to your option 2 recommendation"), so a clean flag
\* no longer means an empty dirty set: it means the stop was orderly,
\* with no writer's row left (StopFlag). A start after one on the same
\* boot (~reboot: the boot id unchanged) over the same instance of the
\* backing filesystem (~newinst: the unique mount id unchanged) is as if
\* dcfs had never stopped (StartTrusts): what the cache holds is what that
\* instance shows, which is all a dcfs that had kept running would know;
\* its dirty rows are carried as they are, and the running rules clear
\* them (a sync point at a request; an atime-only row by its own rule).
\* The start makes no request to the backing device. Only another
\* instance or another boot can show the backing's disk instead of its
\* memory, and then the start recovers as ever, as it does after an
\* unclean stop. (A sync point at the start would add nothing: over a
\* stopped instance the cache still matches what it shows, and a failed
\* ext4 journal commit passes a syncfs anyway, the stop's included.)
\* With a dead connection alive the start recovers too: the code forgets
\* its opens' rows whole (DeadOpenRow) and does not tell them apart.
StartTrusts ==
    dbCur.clean /\ ~fm.reboot /\ ~fm.newinst /\ ~DeadConnectionMayLive
\* A start after a crash of the daemon alone, on the same boot over the same
\* instance with no dead connection alive (CrashCarries), recovers only the
\* rows the crashed run touched: one it carried from an orderly stop and
\* never marked again (`carried`) is as that stop left it, and so are the
\* object and what the instance shows of it, so carrying it once more is
\* what StartTrusts would do (russ's standing order to minimise spin-ups:
\* its recovery would read the disk for a run that wrote nothing). A row
\* the crashed run did touch is recovered: a writer it had may have written
\* on after the crash, unseen (known_bugs/carry_touched_row). `carried`
\* grows only at a start that trusts, so the rows of a crashed run are
\* recovered again by every start until a sync point clears them or a stop
\* is orderly (known_bugs/crash_rows_carried). After a reboot, over another instance or with
\* a dead connection alive everything is recovered and nothing is carried.
CrashCarries == ~fm.reboot /\ ~fm.newinst /\ ~DeadConnectionMayLive
DirtyObjects(d) ==
    (IF d.dirty THEN {"D"} ELSE {}) \cup (IF d.edirty THEN {"E"} ELSE {})
    \cup (IF d.fDirty # "no" THEN {"F"} ELSE {})
CarriedAcross(d) ==
    IF StartTrusts THEN DirtyObjects(d)
    ELSE IF CrashCarries THEN d.carried ELSE {}
\* The cache with only the rows that start recovers dirty.
ToRecover(d) ==
    LET kept == CarriedAcross(d)
    IN [d EXCEPT !.dirty = @ /\ "D" \notin kept,
                 !.edirty = @ /\ "E" \notin kept,
                 !.fDirty = IF "F" \in kept THEN "no" ELSE @]
Recover ==
    /\ mode = "recover"
    /\ \E forget \in IF StartTrusts THEN {{}}
                     ELSE SUBSET PresentNames(RecoverDirty(ToRecover(dbCur))) :
         CommitAfter({dbCur},
                     LET r == [(IF StartTrusts THEN dbCur
                                ELSE [RecoverForgetting(ToRecover(dbCur),
                                                        forget)
                                        EXCEPT !.dirty = dbCur.dirty,
                                               !.fDirty = dbCur.fDirty,
                                               !.fWritten = dbCur.fWritten,
                                               !.edirty = dbCur.edirty])
                                  EXCEPT !.carried = CarriedAcross(dbCur)]
                     IN RecoverMore(IF DeadOpen THEN DeadOpenRow(r)
                                    ELSE LateClose(r)),
                     DeadOpen)
    /\ mode' = "start"
    /\ fm' = [fm EXCEPT !.dheld = DeadOpen, !.durable = @ \/ DeadOpen,
                        !.stale = FALSE]
    /\ UNCHANGED <<bCur, bSeq, seq, inflight, eseq, durableD, ge, running,
                   ps, servedWrong, stamp, muts, crashes, bStop>>

\* StartRun's last transaction, kSync: clean_shutdown = 0 (and the boot id).
\* Then Startup's probe (ProbesDone).
StartRun ==
    /\ mode = "start"
    /\ Commit([dbCur EXCEPT !.clean = FALSE], TRUE)
    /\ mode' = "probe"
    /\ fm' = [fm EXCEPT !.reboot = FALSE, !.newinst = FALSE]
    /\ UNCHANGED <<bCur, bSeq, seq, inflight, eseq, durableD, ge, running,
                   ps, servedWrong, stamp, muts, crashes, bStop>>

\* Not the code (known_bugs/recover_clears_dirty_first, and trace
\* validation's variant of it): RecoverDirty split into two transactions,
\* the first emptying the dirty set, the second forgetting what it was for.
\* A configuration puts it in with Recover <- RecoverClearsDirtyFirst and
\* Modes <- BugModes (the step between is mode "recover2").
BugModes == {"up", "down", "recover", "recover2", "start", "probe",
             "stop_ckpt", "stop_flag"}
RecoverClearsDirtyFirst ==
    \/ /\ mode = "recover" /\ dbCur.dirty
       /\ Commit([dbCur EXCEPT !.dirty = FALSE], FALSE)
       /\ mode' = "recover2"
       /\ UNCHANGED <<bCur, bSeq, seq, inflight, eseq, durableD, ge, fm,
                      running, ps, servedWrong, stamp, muts, crashes, bStop>>
    \/ /\ mode = "recover" /\ ~dbCur.dirty
       /\ mode' = "start"
       /\ UNCHANGED <<bCur, bSeq, dbCur, dbOpts, seq, inflight, eseq, durableD,
                      ge, fm, running, ps, servedWrong, stamp, muts, crashes,
                      bStop>>
    \/ /\ mode = "recover2"
       /\ LET d == [dbCur EXCEPT !.dirty = TRUE] IN
            \E forget \in SUBSET PresentNames(RecoverDirty(d)) :
              Commit(RecoverForgetting(d, forget), FALSE)
       /\ mode' = "start"
       /\ UNCHANGED <<bCur, bSeq, seq, inflight, eseq, durableD, ge, fm,
                      running, ps, servedWrong, stamp, muts, crashes, bStop>>

\* Startup, after InitRoot: the probe of the recovered rows
\* (ProbeRecoveredRows, not modelled for D) ends; the rows stay dirty until
\* a sync point. Then the daemon serves.
\* Step 23.11: for F, ProbeRecoveredRows is modelled: a row in the dirty
\* set for a mutation (RowsToRecover::mutated) whose object is gone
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
                                 !.fDirty = "no", !.fWritten = FALSE,
                                 !.carried = @ \ {"F"},
                                 !.fCap = "unknown",
                                 !.fDent = IF @ = "present" THEN "unknown"
                                           ELSE @], FALSE)
       ELSE UnchangedDB
    /\ UNCHANGED <<bCur, bSeq, seq, inflight, eseq, durableD, ge, fm,
                   running, ps, servedWrong, stamp, muts, crashes, bStop>>

\* Not the code (known_bugs/recovery_clears_dirty): the start takes the
\* recovered rows out of the dirty set when its probe ends, with no syncfs
\* since the crashed run's backing changes (step 12.6b's first version). A
\* configuration puts it in with ProbesDone <- ProbesDoneClearing.
ProbesDoneClearing ==
    /\ mode = "probe"
    /\ Commit([dbCur EXCEPT !.dirty = FALSE], FALSE)
    /\ mode' = "up"
    /\ UNCHANGED <<bCur, bSeq, seq, inflight, eseq, durableD, ge, fm, running,
                   ps, servedWrong, stamp, muts, crashes, bStop>>

\* Unmount: the session loop has stopped, no request is in flight. Every
\* open of F left is the dead mount's from then on (`dlive`, `dw`), which
\* the next start sees as a dead connection. With F open only for reading,
\* DirCacheFS::Destroy records nothing: F's attributes stay unknown and
\* its held_inodes row stays (see BeginShutdown), unless no
\* program has F open any more (StopEndsHold). F1555: with writable
\* opens left (none of them released), Destroy ends their writes
\* (EndWriting, a guard event) and writes F's held_inodes row, keeping its
\* mutation's row (F's attributes are unknown already:
\* WritableOpenUnknown). That row (StopKeepsF) makes the stop not clean
\* (StopFlag), and the next start forgets F's attributes and its
\* security.capability (RecoverDirty), which the dead mount's writes may
\* change on the backing alone (DeadWrite); a phase 1 of the capability
\* at Destroy is not needed (known_bugs/stop_clears_writer_row is what
\* the protection is for).
\* (F3014: the row is an open's from then on, not a written hold's, so
\* that the stop keeps the mutation's row: KeepHolds's MarkHeld.)
DestroyWriting ==
    /\ Commit([dbCur EXCEPT !.fDirty = "mut",
                            !.fHeldMark = TRUE, !.fKnown = {},
                            !.fWHold = FALSE],
              FSetSync)
\* F3014: DESTROY by itself decides nothing for F in the written-file set:
\* a mapping of F may outlive it, so F's written hold stays, its attributes
\* and capability unknown, nothing read, unless no program can store to F
\* any more (StopEndsHold); else the next start asks the one question
\* (DeadConnectionMayLive). The stop is clean either way (StopKeepsF).
\* Option 1 (russ, 2026-12-19): read-only opens left at the stop stay on
\* the dead mount too, and the kernel goes on reading through them; F's
\* held_inodes row stays (a read-only hold always has one: OpenMark,
\* WriterLeavesMark), and the stop may be clean: the next start finds the
\* row and a dead connection, and keeps F unknown until it goes (Recover,
\* DeadOpen), or delivers the late close if it has gone.
\* (A removed F has no row: Destroy writes none for its writers; one whose
\* relink's record failed gets its row back, DestroyReinstates.)
\*
\* Row F3038, the other proof: this mount's superblock may be gone (`gone`),
\* which is why the daemon stops at all after an ordinary umount. Then no
\* open file and no mapping of F through this mount is left (the kernel's
\* fact: kernel_facts_fusectl_test), though the daemon may still count opens
\* (`opens`): the RELEASE of a close(2) is a background request, and a plain
\* FUSE superblock's end aborts the connection, which drops what is queued,
\* with no DESTROY before it (fs/fuse/inode.c:fuse_conn_destroy: fc->destroy
\* is fuseblk's; dev.c:fuse_abort_conn). So the dead mount holds nothing of
\* F more than before, and what the daemon sees of it (`seen`) decides what
\* it records: GoneRow, the releases and the last FORGET that never came.
\* It may miss it (no answer), and then does as for a live one; it never
\* sees a live one as gone: an abort through fusectl, or `umount -f` of a
\* busy mount, ends the connection alone. known_bugs/stop_trusts_abort
\* takes the connection's end for the superblock's.
\* Models: dcfs/superblock_probe.cc SuperblockProbe::Gone
StopSeesGoneCode(gone) == {FALSE, gone}
StopSeesGone(gone) == StopSeesGoneCode(gone)
\* (Kept for an earlier run's dead connection, `dheld`, F's row stays that
\* connection's, whatever this mount's end says.)
GoneRow(d) ==
    IF fm.kh THEN FilledAtForget(ForgetStoreMark(d))
    ELSE CloseRow(d, bCur.f, TRUE, CloseClean(d, bCur.f))
BeginShutdown ==
    /\ mode = "up" /\ \A p \in Procs : ps[p].pc = "idle"
    /\ \E gone \in {g \in BOOLEAN : g => ~fm.map} :
       \E seen \in StopSeesGone(gone) :
         /\ IF fm.rm /\ fm.nm
            THEN DestroyReinstates
            ELSE IF /\ seen /\ dbCur.fRow /\ ~fm.dheld
                    /\ fm.opens > 0 \/ fm.kh
            THEN Commit(GoneRow(dbCur), FALSE)
            ELSE IF fm.writers > 0 /\ ~fm.rm
            THEN DestroyWriting
            ELSE UNCHANGED <<dbCur, dbOpts>>
         /\ fm' = [fm EXCEPT !.opens = 0, !.held = 0, !.writers = 0,
                             !.rm = @ /\ ~fm.nm, !.nm = FALSE,
                             !.seq = IF fm.writers > 0 THEN @ + 1 ELSE @,
                             !.durable = @ \/ (fm.writers > 0 /\ FSetSync),
                             !.dlive = @ + IF gone THEN 0 ELSE fm.opens,
                             !.dw = @ + IF gone THEN 0 ELSE fm.writers,
                             !.kh = FALSE, !.map = FALSE,
                             !.dmap = fm.dmap \/ fm.map,
                             \* (From here the dead mount's writes are
                             \* unseen again, as after any stop:
                             \* DeadUnadopted.)
                             !.dheld = FALSE]
    /\ mode' = "stop_ckpt"
    /\ UNCHANGED <<bCur, bSeq, seq, inflight, eseq, durableD, ge,
                   running, ps, servedWrong, stamp, muts, crashes, bStop>>

\* F1555: a write through a writable open of F that a dead mount holds
\* and its holder still has open (`live`), at any moment: passthrough
\* writes need no daemon (fs/fuse/passthrough.c:fuse_passthrough_write_iter
\* checks no connection), and the kernel's file_remove_privs of the FUSE
\* file gets ENOTCONN, so the backing filesystem removes F's security.capability
\* itself (fs/backing-file.c:backing_file_write_iter;
\* kernel_facts_dead_mount_test, DeadMountFactsTest). dcfs sees nothing of
\* it: F's row holds nothing such a write could make wrong until the start
\* (DeadRowUnknown), and from the start until the dead connection is gone
\* F's row stays unknown and dirty (`dheld`).
DeadWrite ==
    /\ fm.dw > 0 /\ running = None /\ muts < MaxMutations
    /\ BWrite([bCur EXCEPT !.f = stamp, !.fs = stamp, !.fw = stamp,
                           !.fc = FALSE])
    /\ stamp' = stamp + 1 /\ muts' = muts + 1
    /\ fm' = Written(fm)
    /\ UNCHANGED <<dbCur, dbOpts, mode, seq, inflight, eseq, durableD, ge,
                   running, ps, servedWrong, crashes, bStop>>

\* F3014: a store or a punch through a mapping of F that a dead mount's
\* holder still has (`dmap`), at any moment, the daemon up or not, as
\* FMapStore's (MapChange); dcfs sees nothing of it. Its munmap ends it
\* (DeadMunmap), with no request either. A holder of a dead writable open
\* may map F after the crash or the stop (DeadMap: fs/fuse/file.c:
\* fuse_file_mmap's fuse_passthrough_mmap checks no connection).
DeadMap ==
    /\ Mapping /\ fm.dw > 0 /\ ~fm.dmap
    /\ fm' = [fm EXCEPT !.dmap = TRUE]
    /\ UNCHANGED <<bCur, bSeq, dbCur, dbOpts, mode, seq, inflight, eseq,
                   durableD, ge, running, ps, servedWrong, stamp, muts,
                   crashes, bStop>>
DeadMapStore ==
    /\ fm.dmap /\ running = None /\ muts < MaxMutations
    /\ \E b \in MapChanges : BWrite(b)
    /\ stamp' = stamp + 1 /\ muts' = muts + 1
    /\ fm' = Written(fm)
    /\ UNCHANGED <<dbCur, dbOpts, mode, seq, inflight, eseq, durableD, ge,
                   running, ps, servedWrong, crashes, bStop>>
DeadMunmap ==
    /\ fm.dmap
    /\ fm' = [fm EXCEPT !.dmap = FALSE]
    /\ UNCHANGED <<bCur, bSeq, dbCur, dbOpts, mode, seq, inflight, eseq,
                   durableD, ge, running, ps, servedWrong, stamp, muts,
                   crashes, bStop>>

\* A read through an open of F that a dead mount holds and its holder
\* still has open, at any moment, the daemon up or not: passthrough reads
\* need no daemon (kernel_facts_dead_mount_test), so the backing
\* filesystem stamps F's access time, in memory, while dcfs is down,
\* recovering or stopping too. It is why F stays unknown until DeadGone
\* (DeadConnUnknown).
DeadRead ==
    /\ fm.dlive > 0 /\ running = None /\ muts < MaxMutations
    /\ BWrite([bCur EXCEPT !.f = stamp])
    /\ stamp' = stamp + 1 /\ muts' = muts + 1
    /\ UNCHANGED <<dbCur, dbOpts, mode, seq, inflight, eseq, durableD, ge, fm,
                   running, ps, servedWrong, crashes, bStop>>

\* A holder's last close of one of F's opens on a dead mount (`w`: a
\* writable one), at any moment, the daemon up or not. dcfs sees none of
\* it until the last: then the dead connection's directory goes (DeadGone).
DeadEnd ==
    /\ \E w \in BOOLEAN :
         /\ IF w THEN fm.dw > 0 ELSE fm.dlive > fm.dw
         /\ fm' = [fm EXCEPT !.dlive = @ - 1, !.dw = IF w THEN @ - 1 ELSE @]
    /\ UNCHANGED <<bCur, bSeq, dbCur, dbOpts, mode, seq, inflight, eseq,
                   durableD, ge, running, ps, servedWrong, stamp, muts,
                   crashes, bStop>>

\* The dead connection gone, seen by a run that kept F unknown for it
\* (`dheld`): every open and mapping of the dead mount has ended, so dcfs
\* delivers F's late close now (LateClose, with F's guard advanced: a sync
\* point whose syncfs began before the dead mount's last writes must not
\* clear the row), and F is no longer kept unknown.
\* known_bugs/late_close_before_gone moves it
\* before the connection has gone.
DeadGoneWhen == fm.dlive = 0 /\ ~fm.dmap
DeadGone ==
    /\ mode = "up" /\ running = None
    /\ fm.dheld /\ DeadGoneWhen
    \* (If this run holds F now, the row's mark is that hold's: its last
    \* release records and ends it.)
    \* (F3014: nor if F is in this run's written-file set: the row's mark
    \* is its written hold's, which its last FORGET ends.)
    /\ IF fm.held = 0 /\ ~fm.kh THEN Commit(LateClose(dbCur), FALSE)
       ELSE UnchangedDB
    /\ fm' = [fm EXCEPT !.dheld = FALSE, !.seq = @ + 1]
    /\ UNCHANGED <<bCur, bSeq, mode, seq, inflight, eseq, durableD, ge,
                   running, ps, servedWrong, stamp, muts, crashes, bStop>>

\* Row F3038: the stop's proof (russ, 2026-12-22: "Hold the mapping fix
\* until the stop-time proof exists. I do not accept this as a necessary
\* spinup."). If no open file and no mapping of F is left anywhere
\* (NoOpenFileLeft), nothing changes F with no request any more, and the
\* stop ends F's written hold as its last FORGET would (FilledAtForget: F's
\* attributes as its held descriptor's statx reads them, with the unseen
\* store's mark unless the row is a mutation's). The next start on the same
\* boot and instance then trusts the row (StartTrusts) and reads nothing. It
\* need not happen (no descriptor held for F, an answer the kernel cannot
\* give), and then the hold stands.
\* The code asks, then reads, then records: one step here, since no step
\* makes the answer untrue once it is true. The connection is dead, so no
\* open comes through dcfs, and a dead mount's new mapping needs an open
\* (DeadMap: fm.dw > 0).
\* What tells the daemon is a write lease (dcfs/backing.cc NoOpenFileLeft;
\* kernel_facts_lease_test). known_bugs/stop_ends_live_holds ends the hold
\* without asking.
\* An open's hold too: one the daemon still counts (`opens`) and no program
\* has, its RELEASE queued and never read, as a stop by a signal leaves it.
\* It ends as its last release would have ended it (CloseRow, CloseClean), so
\* the next start has no late close to make, whose statx by handle may read
\* the disk (spinup.tla, CleanStartReadsNothing). known_bugs/
\* stop_keeps_closed_open leaves it to that start.
\* Models: dcfs/dir_cache_fs.cc DirCacheFS::EndHoldsNothingCanStoreTo
NoOpenFileLeftCode == fm.dlive = 0 /\ ~fm.dmap
NoOpenFileLeft == NoOpenFileLeftCode
\* (Not one whose writer a dead mount may have let remove a capability F's
\* row holds present: the code never records one present of a file written in
\* the run (CapFillable's `kh`), but a model without "fmap" has no `kh`.)
\* Models: dcfs/dir_cache_fs.cc DirCacheFS::NoProgramHasOpen
StopEndsCode(d) == Mapping \/ d.fDirty # "mut" \/ d.fCap # "present"
StopEnds(d) == StopEndsCode(d)
StopCanEndHold ==
    /\ mode = "stop_ckpt" /\ NoOpenFileLeft
    /\ dbCur.fRow /\ dbCur.fHeldMark /\ bCur.fn /\ StopEnds(dbCur)
StopEndsHold ==
    /\ StopCanEndHold
    /\ Commit(IF dbCur.fWHold THEN FilledAtForget(ForgetStoreMark(dbCur))
              ELSE CloseRow(dbCur, bCur.f, TRUE, CloseClean(dbCur, bCur.f)),
              FALSE)
    /\ UNCHANGED <<bCur, bSeq, mode, seq, inflight, eseq, durableD, ge, fm,
                   running, ps, servedWrong, stamp, muts, crashes, bStop>>

\* FinishRun makes no sync of the backing filesystem (russ, 2026-12-22:
\* "avoiding spinups during shutdown"): the dirty set stays as it is. A
\* TRUNCATE checkpoint (everything committed is now durable) ...
StopCkpt ==
    /\ mode = "stop_ckpt" /\ dbOpts' = {dbCur} /\ mode' = "stop_flag"
    /\ UNCHANGED <<bCur, bSeq, dbCur, seq, inflight, eseq, durableD, ge, fm,
                   running, ps, servedWrong, stamp, muts, crashes, bStop>>

\* ... and clean_shutdown = 1, kSync, unless a writer's hold outlives the
\* stop (a held_inodes row with a mutation's row: DestroyWriting's, or
\* one this run kept for a dead connection): the dead mount may still
\* write, so the next start must forget the row. known_bugs/
\* stop_clears_writer_row overrides it. The process exits.
\* Not a written hold's (F3014): its row holds F's attributes and
\* capability unknown (WrittenUnknown), and a mapping changes nothing else
\* the row holds (WrittenHeld), so the stop may be clean, and the next
\* start distrusts F alone (WrittenClose).
\* Models: dcfs/metadata_cache.cc ListHeldMutationRows
StopKeepsFCode(d) == d.fHeldMark /\ d.fDirty = "mut" /\ ~d.fWHold
StopKeepsF(d) == StopKeepsFCode(d)
StopFlag ==
    /\ mode = "stop_flag"
    /\ Commit([dbCur EXCEPT !.clean = ~StopKeepsF(dbCur)], TRUE)
    /\ mode' = "down"
    /\ ResetMemory
    /\ fm' = [NoF EXCEPT !.lost = fm.lost, !.dlive = fm.dlive, !.dw = fm.dw,
                         !.dmap = fm.dmap]
    /\ UNCHANGED <<bCur, bSeq, servedWrong, stamp, muts, crashes, bStop>>

-----------------------------------------------------------------------------
(* F1442: FS_IOC_SHUTDOWN, the stop of the backing filesystem as if it     *)
(* crashed, as a caller sends it through dcfs (DirCacheFS::Ioctl forwards  *)
(* it with the caller's flag;                                              *)
(* docs/plan/notes/fs-ioc-shutdown-2026-12-19.md). From the stop on the    *)
(* backing filesystem writes nothing to its disk, and every call dcfs      *)
(* makes of it fails: a later remount by the administrator (Remount), or a *)
(* power loss (PowerLoss), finds what a crash at the stop leaves. The      *)
(* model keeps bCur and bSeq moving after the stop (a mutation may still   *)
(* "succeed" in them): that is the backing filesystem's memory only, which *)
(* neither a remount nor a power loss keeps, so it is more than the code   *)
(* meets (whose calls fail with EIO), never less. Sync points fail         *)
(* (FailOpts), as the code's SyncfsMadeDurable makes them;                *)
(* StoppedSyncFails <- StopIgnored puts back a sync point that "succeeds"  *)
(* over the stop (known_bugs/stopped_sync_clears: 6.12's ext4 answers      *)
(* syncfs with 0 once stopped).                                            *)
(***************************************************************************)

\* The flags a stop may come with (include/uapi/linux/fs.h,
\* FS_SHUTDOWN_FLAGS_*): none in a configuration that sends no stop
\* (the default); MC_stop.cfg sends every one (StopFlags <- AllStopFlags).
StopFlags == {}
\* What a remount after a stop with `flag` finds: "default" freezes the
\* filesystem first, which writes everything back (ext4_force_shutdown,
\* xfs_fs_goingdown, btrfs_ioctl_shutdown: bdev_freeze or freeze_super
\* before the stop, Linux v7.3-rc7), so the state now; "logflush" commits
\* the log first and "nologflush" nothing, so any state a crash may leave
\* (the model's abstraction of data makes the two one: BCrash).
StopStates(flag) == IF flag = "default" THEN {bCur} ELSE BCrash

\* The stop, at any moment the daemon serves and no request is between two
\* of its syscalls. The code serves one request at a time, so the stop
\* lands between two whole requests; the model lets it land inside one as
\* well (a stop made on the backing mount itself, fault_shutdown_test's).
\* A stop counts against MaxCrashes (it is a crash of the backing
\* filesystem), which keeps the behaviours finite.
BackingStop(flag) ==
    /\ mode = "up" /\ running = None /\ ~Stopped
    /\ crashes < MaxCrashes /\ crashes' = crashes + 1
    /\ \E t \in StopStates(flag) : bStop' = {t}
    /\ UNCHANGED <<bCur, bSeq, dbCur, dbOpts, mode, seq, inflight, eseq,
                   durableD, ge, fm, running, ps, servedWrong, stamp, muts>>

\* The administrator's remount of the stopped backing filesystem while dcfs
\* is down (docs/design.md, "A crashed backing filesystem"): it is the state
\* the stop left, and runs again. F's cached attributes may be behind it now
\* as after a power loss (FBehind). A start over a backing filesystem still
\* stopped is Restart as ever (ext4's start succeeds and serves nothing new;
\* fault_shutdown_test).
Remount ==
    /\ mode = "down" /\ Stopped
    /\ bCur' = StopState /\ bSeq' = <<StopState>> /\ bStop' = NoStop
    /\ fm' = [fm EXCEPT !.lost = @ \/ FBehind(dbCur, StopState),
                        !.newinst = TRUE]
    /\ UNCHANGED <<dbCur, dbOpts, mode, seq, inflight, eseq, durableD, ge,
                   running, ps, servedWrong, stamp, muts, crashes>>

-----------------------------------------------------------------------------
(* The specification. *)

\* A new database: nothing cached (F's row, if F exists, with nothing
\* known of it). (An operator of the backing filesystem's first state b, so
\* that spinup.tla's InitWith can start from a cache filled from it.)
NewDB(b) ==
    [dent |-> [n \in Names |-> NoRow], complete |-> FALSE,
     epoch |-> 0, attrValid |-> FALSE, attr |-> 0, attrBad |-> FALSE,
     dirty |-> FALSE,
     clean |-> FALSE, fRow |-> FInitExists, fDent |-> "unknown",
     fValid |-> FALSE, fAttr |-> 0, fattrBad |-> FALSE, fDirty |-> "no",
     fWritten |-> FALSE, fCap |-> "unknown",
     fHeldMark |-> FALSE, fKnown |-> {}, fWHold |-> FALSE,
     eattrValid |-> FALSE, eattr |-> 0, eattrBad |-> FALSE,
     edirty |-> FALSE, carried |-> {}, later |-> FALSE]

\* The first state, with the database DB(b) for the backing filesystem's b.
InitWith(DB(_)) ==
    /\ \E present \in InitPresent :
         bCur = [names |-> [n \in Names |-> IF n \in present THEN InitObj(n)
                                            ELSE NoObj],
                 ver |-> 0, ever |-> 0, f |-> 0, fs |-> 0, fn |-> FInitExists,
                 fw |-> 0, fc |-> CapModelled, data |-> InitData]
    /\ bSeq = <<bCur>>
    /\ dbCur = DB(bCur)
    /\ dbOpts = {dbCur}
    /\ mode = "up"
    /\ seq = 0 /\ inflight = 0 /\ eseq = 0 /\ durableD = FALSE
    /\ running = None
    /\ ps = [p \in Procs |-> IdleProc]
    /\ servedWrong = FALSE
    /\ fm = NoF
    /\ stamp = NumNames + 1 /\ muts = 0 /\ crashes = 0
    /\ ge = NoE
    /\ bStop = NoStop

Init == InitWith(NewDB)

\* A crash while serving, during startup recovery (Restart's steps up to
\* StartRun), or during a clean shutdown: Crash, split only so that TLC's
\* coverage shows each fires (step 12.6: a crash during recovery must be
\* reachable for RecoveryIdempotent to mean anything).
StopModes == {"stop_ckpt", "stop_flag"}
CrashServing == mode = "up" /\ Crash
CrashRecovering == mode \notin {"up", "down"} \cup StopModes /\ Crash
CrashStopping == mode \in StopModes /\ Crash

\* The steps of the request in slot p after its first (Arrive).
RequestStep(p) ==
    \/ LookupStep(p) \/ ResolveProbe(p) \/ ResolveCommit(p)
    \/ PopulateRead(p) \/ PopulateCommit(p)
    \/ ReaddirStep(p) \/ ReaddirplusStat(p) \/ ReaddirplusFill(p)
    \/ GetattrStat(p) \/ GetattrFill(p)
    \/ CreateSyscall(p) \/ CreateProbe(p) \/ CreateDirStat(p)
    \/ CreatePhase3Owned(p) \/ CreatePhase3NotOwned(p)
    \/ CreatePhase3Failed(p)
    \/ CreateFailed(p)
    \/ UnlinkPhase1(p) \/ UnlinkSyscall(p) \/ UnlinkDirStat(p)
    \/ UnlinkPhase3Owned(p) \/ UnlinkPhase3NotOwned(p)
    \/ UnlinkPhase3Failed(p)
    \/ UnlinkFailed(p)
    \/ RenameResolveDst(p) \/ RenamePhase1(p) \/ RenameSyscall(p)
    \/ RenamePhase1Failed(p)
    \/ RenameDirStat(p) \/ RenameDirStatE(p)
    \/ RenamePhase3Owned(p) \/ RenamePhase3NotOwned(p)
    \/ RenameFailed(p) \/ RenameFailed2(p) \/ RenamePhase3Failed(p)
    \/ RenameWait(p) \/ UnlinkWait(p)
    \/ AttrChangeSyscall(p) \/ AttrChangeDirStat(p)
    \/ AttrChangePhase3Owned(p) \/ AttrChangePhase3NotOwned(p)
    \/ AttrChangePhase3Failed(p)
    \/ EAttrChangeSyscall(p) \/ EAttrChangeStat(p) \/ EAttrChangePhase3(p)
    \/ SyncClearDirty(p)
    \/ WriteSyscall(p) \/ WriteReply(p) \/ FsyncReply(p)
    \/ Interrupt(p)
    \/ FileReleaseStat(p) \/ FileReleaseFill(p)
    \/ FileGetattrStat(p) \/ FileGetattrFill(p)
    \/ FileRefreshStat(p) \/ FileRefreshFill(p)
    \/ FileWritingStat(p) \/ FileWritingFill(p)
    \/ FileSetSyscall(p) \/ FileSetPhase3Stat(p) \/ FileSetEnd(p)
    \/ FileCapStat(p) \/ FileCapFill(p)
    \/ FileCreateSyscall(p) \/ FileCreateProbe(p) \/ FileCreateDirStat(p)
    \/ FileCreatePhase3(p)
    \/ FileCreateMark(p) \/ FileCreateFailed(p) \/ FileLookupCommit(p)
    \/ FileCreatePhase3Failed(p)

Next ==
    \/ \E p \in Procs : Arrive(p) \/ RequestStep(p) \/ InterruptArrives(p)
    \/ FRead \/ FPWrite \/ AtimeExpiry \/ CacheDurable \/ Prune \/ KernelWriteback
    \/ CrashServing \/ CrashRecovering \/ CrashStopping
    \/ Restart \/ Recover \/ StartRun \/ ProbesDone
    \/ BeginShutdown \/ StopEndsHold \/ StopCkpt \/ StopFlag
    \/ DeadWrite \/ DeadRead \/ DeadEnd \/ DeadGone
    \/ FMap \/ FMapStore \/ FMunmap \/ FForget
    \/ DeadMap \/ DeadMapStore \/ DeadMunmap
    \/ \E flag \in StopFlags : BackingStop(flag)
    \/ Remount
    \/ FRetire \/ FRelink \/ FRelinkFails

\* Startup and shutdown steps are never postponed forever.
Fairness ==
    /\ WF_vars(Restart) /\ WF_vars(Recover) /\ WF_vars(StartRun)
    /\ WF_vars(ProbesDone)
    /\ WF_vars(StopCkpt) /\ WF_vars(StopFlag)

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

=============================================================================
