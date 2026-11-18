\* SPDX-License-Identifier: MIT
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
ResolveProbe(p)    == (RNProbe(p) \/ RNProbeFails(p)) /\ F
ResolveCommit(p)   == RNCommit(p) /\ F
PopulateRead(p)    == PDRead(p) /\ F
PopulateCommit(p)  == PDCommit(p) /\ F
ReaddirStep(p)     == RD(p) /\ F
ReaddirWait(p)     == RDRetry(p) /\ F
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

\* F818: a mutation of D that waited for a listing (M_blocked,
\* BlockBehindListing) once that listing has recorded or replied: its
\* phase 1, as on its way there (an unlink's and a rename's verified
\* again), without waiting for another listing that holds by now.
BlockedStart(p) ==
    /\ At(p, "M_blocked") /\ ps[p].by = None
    /\ LET r == ps[p] IN
       CASE r.kind \in {"create", "linkcreate"} -> C1From(p, r)
         [] r.kind \in {"attrchange", "drename"} -> A1From(p, r)
         [] r.kind = "unlink" -> U1From(p, r)
         [] r.kind = "rename" -> R1From(p, r)
         [] r.kind = "fcreate" -> FCreateFrom(p, r)
MutationStart(p) == BlockedStart(p) /\ F

-----------------------------------------------------------------------------
(* Crashes, startup recovery (backing::StartRun) and clean shutdown        *)
(* (backing::FinishRun).                                                   *)

\* The daemon's memory is gone: no request, no guard, no durable-set entry.
ResetMemory ==
    /\ seq' = 0 /\ inflight' = 0 /\ eseq' = 0 /\ durableD' = FALSE
    /\ nseq' = [x \in Names |-> 0]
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
    /\ UNCHANGED <<bCur, bSeq, dbCur, dbOpts, seq, inflight, eseq, nseq,
                   durableD, ge, fm, running, ps, servedWrong, stamp, muts,
                   crashes>>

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
                   !.fWritten = FALSE,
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
\* probe its rows. RecoverMore is what else the start does to the database
\* it commits: nothing in the code; spinup.tla's configurations put in
\* another recovery's (RecoverMore <- ForgetAtimes). An operator of its
\* own, not an argument of Recover, so that TLC's coverage still names the
\* action Recover.
RecoverMore(d) == d
Recover ==
    /\ mode = "recover"
    /\ \E forget \in SUBSET PresentNames(RecoverDirty(dbCur)) :
         Commit(RecoverMore([RecoverForgetting(dbCur, forget)
                                EXCEPT !.dirty = dbCur.dirty,
                                       !.fDirty = dbCur.fDirty,
                                       !.fWritten = dbCur.fWritten,
                                       !.edirty = dbCur.edirty]),
                FALSE)
    /\ mode' = "start"
    /\ UNCHANGED <<bCur, bSeq, seq, inflight, eseq, nseq, durableD, ge, fm,
                   running, ps, servedWrong, stamp, muts, crashes>>

\* StartRun's last transaction, kSync: clean_shutdown = 0 (and the boot id).
\* Then backing::Startup's probe (ProbesDone).
StartRun ==
    /\ mode = "start"
    /\ Commit([dbCur EXCEPT !.clean = FALSE], TRUE)
    /\ mode' = "probe"
    /\ UNCHANGED <<bCur, bSeq, seq, inflight, eseq, nseq, durableD, ge, fm,
                   running, ps, servedWrong, stamp, muts, crashes>>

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
       /\ UNCHANGED <<bCur, bSeq, seq, inflight, eseq, nseq, durableD, ge, fm,
                      running, ps, servedWrong, stamp, muts, crashes>>
    \/ /\ mode = "recover" /\ ~dbCur.dirty
       /\ mode' = "start"
       /\ UNCHANGED <<bCur, bSeq, dbCur, dbOpts, seq, inflight, eseq, nseq,
                      durableD, ge, fm, running, ps, servedWrong, stamp, muts,
                      crashes>>
    \/ /\ mode = "recover2"
       /\ LET d == [dbCur EXCEPT !.dirty = TRUE] IN
            \E forget \in SUBSET PresentNames(RecoverDirty(d)) :
              Commit(RecoverForgetting(d, forget), FALSE)
       /\ mode' = "start"
       /\ UNCHANGED <<bCur, bSeq, seq, inflight, eseq, nseq, durableD, ge, fm,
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
                                 !.fDirty = "no", !.fWritten = FALSE,
                                 !.fDent = IF @ = "present" THEN "unknown"
                                           ELSE @], FALSE)
       ELSE UnchangedDB
    /\ UNCHANGED <<bCur, bSeq, seq, inflight, eseq, nseq, durableD, ge, fm,
                   running, ps, servedWrong, stamp, muts, crashes>>

\* Not the code (known_bugs/recovery_clears_dirty): the start takes the
\* recovered rows out of the dirty set when its probe ends, with no syncfs
\* since the crashed run's backing changes (step 12.6b's first version). A
\* configuration puts it in with ProbesDone <- ProbesDoneClearing.
ProbesDoneClearing ==
    /\ mode = "probe"
    /\ Commit([dbCur EXCEPT !.dirty = FALSE], FALSE)
    /\ mode' = "up"
    /\ UNCHANGED <<bCur, bSeq, seq, inflight, eseq, nseq, durableD, ge, fm,
                   running, ps, servedWrong, stamp, muts, crashes>>

\* Unmount: the session loop has stopped, no request is in flight. (With F
\* still open, DirCacheFS::Destroy makes a last held fill of it and stops
\* counting it as open, so that the shutdown is clean; not modelled apart:
\* BeginShutdown waits for F's release. A read the kernel makes through F
\* after the daemon is gone is not seen: README "Limitations".)
BeginShutdown ==
    /\ mode = "up" /\ \A p \in Procs : ps[p].pc = "idle"
    /\ fm.held = 0
    /\ mode' = "stop_sync"
    /\ UNCHANGED <<bCur, bSeq, dbCur, dbOpts, seq, inflight, eseq, nseq,
                   durableD, ge, fm, running, ps, servedWrong, stamp, muts,
                   crashes>>

\* FinishRun: a sync point (syncfs, then ClearDirty) ...
StopSync ==
    /\ mode = "stop_sync" /\ bSeq' = Syncfs /\ mode' = "stop_clear"
    /\ UNCHANGED <<bCur, dbCur, dbOpts, seq, inflight, eseq, nseq, durableD, ge,
                   fm, running, ps, servedWrong, stamp, muts, crashes>>

StopClear ==
    /\ mode = "stop_clear"
    /\ Commit([dbCur EXCEPT !.dirty = FALSE, !.fDirty = "no",
                            !.fWritten = FALSE, !.edirty = FALSE],
              FALSE)
    /\ durableD' = FALSE /\ mode' = "stop_ckpt"
    /\ fm' = [fm EXCEPT !.durable = FALSE]
    /\ ge' = [ge EXCEPT !.durable = FALSE]
    /\ UNCHANGED <<bCur, bSeq, seq, inflight, eseq, nseq, running, ps,
                   servedWrong, stamp, muts, crashes>>

\* ... a TRUNCATE checkpoint (everything committed is now durable) ...
StopCkpt ==
    /\ mode = "stop_ckpt" /\ dbOpts' = {dbCur} /\ mode' = "stop_flag"
    /\ UNCHANGED <<bCur, bSeq, dbCur, seq, inflight, eseq, nseq, durableD, ge,
                   fm, running, ps, servedWrong, stamp, muts, crashes>>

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

\* A new database: nothing cached (F's row, if F exists, with nothing
\* known of it). (An operator of the backing filesystem's first state b, so
\* that spinup.tla's InitWith can start from a cache filled from it.)
NewDB(b) ==
    [dent |-> [n \in Names |-> NoRow], complete |-> FALSE,
     epoch |-> 0, attrValid |-> FALSE, attr |-> 0, dirty |-> FALSE,
     clean |-> FALSE, fRow |-> FInitExists, fDent |-> "unknown",
     fValid |-> FALSE, fAttr |-> 0, fDirty |-> "no",
     fWritten |-> FALSE,
     eattrValid |-> FALSE, eattr |-> 0, edirty |-> FALSE]

\* The first state, with the database DB(b) for the backing filesystem's b.
InitWith(DB(_)) ==
    /\ \E present \in InitPresent :
         bCur = [names |-> [n \in Names |-> IF n \in present THEN InitObj(n)
                                            ELSE NoObj],
                 ver |-> 0, ever |-> 0, f |-> 0, fs |-> 0, fn |-> FInitExists,
                 fw |-> 0, data |-> InitData]
    /\ bSeq = <<bCur>>
    /\ dbCur = DB(bCur)
    /\ dbOpts = {dbCur}
    /\ mode = "up"
    /\ seq = 0 /\ inflight = 0 /\ eseq = 0 /\ durableD = FALSE
    /\ nseq = [x \in Names |-> 0]
    /\ running = None
    /\ ps = [p \in Procs |-> IdleProc]
    /\ servedWrong = FALSE
    /\ fm = NoF
    /\ stamp = NumNames + 1 /\ muts = 0 /\ crashes = 0
    /\ ge = NoE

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
    \/ ReaddirStep(p) \/ ReaddirWait(p)
    \/ ReaddirplusStat(p) \/ ReaddirplusFill(p)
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
    \/ MutationStart(p)

Next ==
    \/ \E p \in Procs : Arrive(p) \/ RequestStep(p) \/ InterruptArrives(p)
    \/ FRead \/ AtimeExpiry \/ CacheDurable \/ Prune \/ KernelWriteback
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

\* F818: as FairSpec, but a mutation's backing syscall may never come (a
\* slow disk, a hung network mount): each slot's own steps are fair except
\* that syscall step, while the mutation is in flight and holds no thread.
\* An interruption point there still acts (Interrupt, its only step once
\* the request is interrupted). A request that waits for that mutation to
\* end replies after its interrupt only if its wait is an interruption
\* point (MC_interrupt_hung.cfg). Strongly fair, where FairSpec is weakly:
\* without the kernel's lock, an endless stream of listings in another
\* slot, each interrupted in its wait, holds the thread once per listing
\* (between its population and its check, RD), so the hung mutation's
\* Interrupt is enabled only on and off, and weak fairness lets TLC
\* postpone it forever. The coroutine loop the model's wait stands for
\* resumes every ready request, which strong fairness says.
HungPcs == {"C_sys", "U_sys", "R_sys", "A_sys"}
HungRequestFairness ==
    \A p \in Procs :
        SF_vars(RequestStep(p) /\ (ps[p].pc \notin HungPcs \/ Sees(ps[p])))
HungSpec == Spec /\ HungRequestFairness

\* F818, the merge's liveness (MC_merge_liveness*.cfg): every request step
\* strongly fair, the syscalls included. A step waits for `running` only
\* because the model runs each stretch of code between two syscalls as
\* one step; in the daemon the stretches of different requests run side
\* by side. With the merge no listing waits, so an endless stream of
\* listings in one slot takes `running` once per listing (from its
\* population's record to its reply), and a mutation's phase 3 in another
\* slot is enabled only on and off: weak fairness lets TLC postpone it
\* forever (limitations/merge_weak_fairness.cfg). Under option (a) the
\* listing waited for that mutation instead, which FairSpec sufficed for.
StrongRequestFairness == \A p \in Procs : SF_vars(RequestStep(p))
StrongFairSpec == Spec /\ StrongRequestFairness

=============================================================================
