\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------------- MODULE dcfs_steps -----------------------------
EXTENDS dcfs_borndirty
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
\* The flags a rename arrives with: none (the rename configurations
\* override RenameFlags: AllRenameFlags adds RENAME_NOREPLACE and
\* RENAME_EXCHANGE, PlainOrWhiteout adds RENAME_WHITEOUT).
RenameFlags == {"none"}
\* The sets of names D may start with (Init): any (a litmus configuration
\* fixes them: InitPresent <- ...).
InitPresent == SUBSET Names

Arrive(p) ==
    /\ ps[p].pc = "idle" /\ mode = "up" /\ running = None
    \* (F1555: the start's scan comes before the first request: Adopt.)
    /\ fm.dead = 0 \/ fm.scanned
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
       \* holds a nodeid of F only once dcfs replied an entry for it).
       \/ /\ "fopen" \in Requests /\ fm.opens < Cardinality(Procs)
          /\ dbCur.fRow /\ bCur.fn
          /\ FOpen(p, NewReq("fopen", None, None, None, None, None, FALSE))
          /\ UNCHANGED muts
       \/ /\ "fopenw" \in Requests /\ fm.opens < Cardinality(Procs)
          /\ dbCur.fRow /\ bCur.fn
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
PopulateCommit(p)  == PDCommit(p) /\ F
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
FileReleaseStat(p) == FStat(p, "FR_stat", "FR_fill") /\ F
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
\* F1555: this run's writable opens of F that are not a dead mount's it
\* adopted (those are in `dead` already).
OwnWriters == IF fm.adopted THEN fm.writers - fm.dead ELSE fm.writers
\* F1442: a stopped backing filesystem (BackingStop) wrote nothing since its
\* stop, so a power loss leaves it as the stop left it, and the reboot
\* mounts it again.
PowerLoss ==
    /\ \E s \in dbOpts, t \in (IF Stopped THEN bStop ELSE BCrash) :
         /\ dbCur' = s /\ dbOpts' = {s}
         /\ bCur' = t /\ bSeq' = <<t>>
         /\ fm' = [NoF EXCEPT !.lost = fm.lost \/ FBehind(s, t)]
    /\ bStop' = NoStop
\* (F1555: the dead mount keeps its writable opens, the daemon's own and
\* those it adopted, OwnWriters: the kernel's files outlive the daemon.)
DaemonCrash ==
    /\ UNCHANGED <<bCur, bSeq, dbCur, dbOpts, bStop>>
    /\ fm' = [NoF EXCEPT !.lost = fm.lost, !.dead = fm.dead + OwnWriters,
                         !.live = fm.live + OwnWriters]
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
    /\ UNCHANGED <<bCur, bSeq, dbCur, dbOpts, seq, inflight, eseq, durableD, ge,
                   fm, running, ps, servedWrong, stamp, muts, bStop>>

\* RecoverDirty, one transaction at normal durability: for a dirty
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
\* (And F's xattrs, its security.capability, for a mutation's row:
\* RecoverDirty's kSqlRecoverResetXattrs, rows with atime_only = 0.)
RecoverF(d) ==
    IF d.fDirty # "no"
    THEN [d EXCEPT !.fValid = FALSE, !.fAttr = 0, !.fDirty = "no",
                   !.fWritten = FALSE,
                   !.fDent = IF @ = "present" THEN "unknown" ELSE @,
                   !.fCap = IF d.fDirty = "mut" THEN "unknown" ELSE @]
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
\* First the start's TRUNCATE checkpoint (Migrate, before anything
\* commits), a durable point: every frame the start then commits is of a
\* new WAL generation, so none can repeat the bytes of a commit a power
\* loss dropped (cachefs_wal.tla's OpenRestart and Started;
\* known_bugs/cachefs_wal_no_ckpt_at_open). A crash before it is a crash
\* in mode "recover" before this step, with dbOpts as it was.
Recover ==
    /\ mode = "recover"
    /\ \E forget \in SUBSET PresentNames(RecoverDirty(dbCur)) :
         CommitAfter({dbCur},
                     RecoverMore([RecoverForgetting(dbCur, forget)
                                    EXCEPT !.dirty = dbCur.dirty,
                                           !.fDirty = dbCur.fDirty,
                                           !.fWritten = dbCur.fWritten,
                                           !.edirty = dbCur.edirty]),
                     FALSE)
    /\ mode' = "start"
    /\ UNCHANGED <<bCur, bSeq, seq, inflight, eseq, durableD, ge, fm, running,
                   ps, servedWrong, stamp, muts, crashes, bStop>>

\* StartRun's last transaction, kSync: clean_shutdown = 0 (and the boot id).
\* Then Startup's probe (ProbesDone).
StartRun ==
    /\ mode = "start"
    /\ Commit([dbCur EXCEPT !.clean = FALSE], TRUE)
    /\ mode' = "probe"
    /\ UNCHANGED <<bCur, bSeq, seq, inflight, eseq, durableD, ge, fm, running,
                   ps, servedWrong, stamp, muts, crashes, bStop>>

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
                                 !.fDirty = "no", !.fWritten = FALSE,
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

\* Unmount: the session loop has stopped, no request is in flight. (With F
\* still open only for reading, DirCacheFS::Destroy makes a last held fill
\* of it and stops counting it as open, so that the shutdown is clean; not
\* modelled apart: BeginShutdown waits for such an open's release. A read
\* the kernel makes through F after the daemon is gone is not seen: README
\* "Limitations".)
\* F1555: with every open of F left a writable one (fm.held = fm.writers,
\* none of them released), Destroy ends their writes (EndWriting, a guard
\* event) and makes F's security.capability unknown again unless the row
\* holds it absent, as a write's phase 1 does (DestroyCap): a getxattr
\* during the open may have recorded it, and the kernel may still write F
\* through the dead mount, which removes it on the backing alone
\* (DeadWrite). F's attributes are unknown already (WritableOpenUnknown).
\* The row stays dirty for StopClear to clear after StopSync's syncfs, and
\* every writable open is the dead mount's from then on (`dead`), for the
\* next start to adopt.
DestroyCapCode(c) == CapPhase1Code(c)
DestroyCap(c) == DestroyCapCode(c)
DestroyWriting ==
    /\ Commit([dbCur EXCEPT !.fDirty = "mut", !.fCap = DestroyCap(dbCur.fCap)],
              FSetSync)
    /\ fm' = [fm EXCEPT !.opens = 0, !.held = 0, !.writers = 0,
                        !.seq = @ + 1, !.durable = @ \/ FSetSync,
                        !.dead = fm.dead + OwnWriters, !.adopted = FALSE,
                        !.live = fm.live + OwnWriters]
BeginShutdown ==
    /\ mode = "up" /\ \A p \in Procs : ps[p].pc = "idle"
    /\ fm.dead = 0 \/ fm.scanned
    /\ fm.held = fm.writers
    /\ IF fm.writers > 0
       THEN DestroyWriting
       ELSE UNCHANGED <<dbCur, dbOpts, fm>>
    /\ mode' = "stop_sync"
    /\ UNCHANGED <<bCur, bSeq, seq, inflight, eseq, durableD, ge,
                   running, ps, servedWrong, stamp, muts, crashes, bStop>>

\* F1555: a write through a writable open of F that a dead mount holds
\* and its holder still has open (`live`), at any moment: passthrough
\* writes need no daemon (fs/fuse/passthrough.c:fuse_passthrough_write_iter
\* checks no connection), and the kernel's file_remove_privs of the FUSE
\* file gets ENOTCONN, so the backing filesystem removes F's security.capability
\* itself (fs/backing-file.c:backing_file_write_iter;
\* kernel_facts_dead_mount_test, DeadMountFactsTest). dcfs sees nothing of
\* it; until the start adopts the open (Adopt), F's row holds nothing such
\* a write could make wrong (DeadRowUnknown), and once it has, the write is
\* one of a writable open's, as FPWrite's, but for the capability.
DeadWrite ==
    /\ fm.live > 0 /\ running = None /\ muts < MaxMutations
    /\ BWrite([bCur EXCEPT !.f = stamp, !.fs = stamp, !.fw = stamp,
                           !.fc = FALSE])
    /\ stamp' = stamp + 1 /\ muts' = muts + 1
    /\ fm' = Written(fm)
    /\ UNCHANGED <<dbCur, dbOpts, mode, seq, inflight, eseq, durableD, ge,
                   running, ps, servedWrong, crashes, bStop>>

\* F1596: a holder's last close of a writable open of F on a dead mount,
\* at any moment, the daemon up or not: nothing of it reaches dcfs but the
\* event a watch of the backing file sees, after which the open's end
\* (FReleaseFrom) may come at any later point, between other requests (the
\* rescan of /proc runs on a helper thread, DeadHolderScan, and its result
\* is applied when the serving thread next waits). Only of an adopted open,
\* while the run that adopted it serves (DeadCloseWhen): a close before the
\* next start's look leaves that start nothing to adopt, and the dead
\* mount's writes before it unmarked, which no configuration but
\* limitations/dead_close_before_start checks (F1555's gap, found by this
\* step; F1596 is about the closes of adopted opens).
DeadCloseWhen == mode = "up" /\ fm.adopted
DeadClose ==
    /\ fm.live > 0 /\ DeadCloseWhen
    /\ fm' = [fm EXCEPT !.live = @ - 1]
    /\ UNCHANGED <<bCur, bSeq, dbCur, dbOpts, mode, seq, inflight, eseq,
                   durableD, ge, running, ps, servedWrong, stamp, muts,
                   crashes, bStop>>

\* F1555: the start's scan for the writable opens a dead mount of an
\* earlier run holds (ProcDir::FindDeadHolders, before dcfs
\* serves), and their adoption (DirCacheFS::Adopt): each is a writable
\* open of F from then on, with FOpenW's phase 1 (F's attributes and its
\* capability unknown, its row a mutation's), counted in `writers`; its
\* last close, which a watch of the backing file sees, is its release
\* (FReleaseFrom). AdoptCode is the code; AdoptNothing is F1555's first
\* version, and a start without fusectl, which skips the scan
\* (limitations/dead_writers_no_fusectl, AdoptStep <- AdoptNothing).
\* (F1596: the scan finds the opens their holders still have, `live`; the
\* others were closed before it, and their ends are past. None found, none
\* is adopted.)
AdoptCode ==
    LET sync == FSetSync IN
    IF fm.live = 0
    THEN UnchangedDB /\ fm' = [fm EXCEPT !.scanned = TRUE, !.dead = 0]
    ELSE /\ Commit([dbCur EXCEPT !.fValid = FALSE, !.fAttr = 0,
                                 !.fDirty = "mut", !.fWritten = TRUE,
                                 !.fCap = "unknown"],
                   sync)
         /\ fm' = [fm EXCEPT !.opens = @ + fm.live, !.held = @ + fm.live,
                             !.writers = @ + fm.live, !.durable = @ \/ sync,
                             !.seq = @ + 1, !.lost = FALSE, !.scanned = TRUE,
                             !.adopted = TRUE, !.dead = fm.live]
AdoptNothing ==
    UnchangedDB /\ fm' = [fm EXCEPT !.scanned = TRUE]
AdoptStep == AdoptCode
Adopt ==
    /\ mode = "up" /\ running = None /\ fm.dead > 0 /\ ~fm.scanned
    /\ AdoptStep
    /\ UNCHANGED <<bCur, bSeq, mode, seq, inflight, eseq, durableD, ge,
                   running, ps, servedWrong, stamp, muts, crashes, bStop>>

\* FinishRun: a sync point (syncfs, then ClearDirty) ...
StopSync ==
    /\ mode = "stop_sync" /\ ~StopFailsSync
    /\ bSeq' = Syncfs /\ mode' = "stop_clear"
    /\ UNCHANGED <<bCur, dbCur, dbOpts, seq, inflight, eseq, durableD, ge, fm,
                   running, ps, servedWrong, stamp, muts, crashes, bStop>>

StopClear ==
    /\ mode = "stop_clear"
    /\ Commit([dbCur EXCEPT !.dirty = FALSE, !.fDirty = "no",
                            !.fWritten = FALSE, !.edirty = FALSE],
              FALSE)
    /\ durableD' = FALSE /\ mode' = "stop_ckpt"
    /\ fm' = [fm EXCEPT !.durable = FALSE]
    /\ ge' = [ge EXCEPT !.durable = FALSE]
    /\ UNCHANGED <<bCur, bSeq, seq, inflight, eseq, running, ps, servedWrong,
                   stamp, muts, crashes, bStop>>

\* F1442: over a stopped backing filesystem the sync point fails (its
\* syncfs, or SyncfsMadeDurable's fsync of the source's root; the kernel
\* facts of kernel_facts_shutdown_test.cc and kernel_facts_test.cc), so
\* FinishRun returns before ClearDirty, the clean-shutdown flag stays 0 and
\* the process exits: the dirty set is the next start's to recover.
StopSyncFails ==
    /\ mode = "stop_sync" /\ StopFailsSync
    /\ mode' = "down"
    /\ ResetMemory
    /\ fm' = [NoF EXCEPT !.lost = fm.lost, !.dead = fm.dead, !.live = fm.live]
    /\ UNCHANGED <<bCur, bSeq, dbCur, dbOpts, servedWrong, stamp, muts, crashes,
                   bStop>>

\* ... a TRUNCATE checkpoint (everything committed is now durable) ...
StopCkpt ==
    /\ mode = "stop_ckpt" /\ dbOpts' = {dbCur} /\ mode' = "stop_flag"
    /\ UNCHANGED <<bCur, bSeq, dbCur, seq, inflight, eseq, durableD, ge, fm,
                   running, ps, servedWrong, stamp, muts, crashes, bStop>>

\* ... and clean_shutdown = 1, kSync (the dirty set is empty: Destroy
\* ended every writable open's writes). The process exits.
StopFlag ==
    /\ mode = "stop_flag"
    /\ Commit([dbCur EXCEPT !.clean = TRUE], TRUE)
    /\ mode' = "down"
    /\ ResetMemory
    /\ fm' = [NoF EXCEPT !.lost = fm.lost, !.dead = fm.dead, !.live = fm.live]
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
(* (FailOpts, StopSyncFails), as the code's SyncfsMadeDurable makes them;  *)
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
\* well (a stop made on the backing mount itself, fault_shutdown.sh's).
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
\* fault_shutdown.sh).
Remount ==
    /\ mode = "down" /\ Stopped
    /\ bCur' = StopState /\ bSeq' = <<StopState>> /\ bStop' = NoStop
    /\ fm' = [fm EXCEPT !.lost = @ \/ FBehind(dbCur, StopState)]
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
     eattrValid |-> FALSE, eattr |-> 0, eattrBad |-> FALSE,
     edirty |-> FALSE]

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
    \/ CreateSyscall(p) \/ CreateProbe(p) \/ CreateDirStat(p)
    \/ CreatePhase3Owned(p) \/ CreatePhase3NotOwned(p)
    \/ CreatePhase3Failed(p)
    \/ CreateFailed(p)
    \/ UnlinkPhase1(p) \/ UnlinkSyscall(p) \/ UnlinkDirStat(p)
    \/ UnlinkPhase3Owned(p) \/ UnlinkPhase3NotOwned(p)
    \/ UnlinkPhase3Failed(p)
    \/ UnlinkFailed(p)
    \/ RenameResolveDst(p) \/ RenamePhase1(p) \/ RenameSyscall(p)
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
    \/ BeginShutdown \/ StopSync \/ StopClear \/ StopCkpt \/ StopFlag
    \/ StopSyncFails
    \/ DeadWrite \/ DeadClose \/ Adopt
    \/ \E flag \in StopFlags : BackingStop(flag)
    \/ Remount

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

=============================================================================
