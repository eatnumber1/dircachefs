\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------------ MODULE view_fold ------------------------------
(***************************************************************************)
(* Not the code: for each fold of MC.tla's View, a step that reads what    *)
(* the fold forgets, so that the fold merges states with different futures *)
(* (row F3063). MCview.tla's configurations keep what View folds, so they  *)
(* must find what such a step breaks: each view_fold_*.cfg here is         *)
(* view_bisect/MC_atime_unfolded.cfg, or for the two folds of the epoch    *)
(* MC_atime_epoch.cfg, with MaxMutations 2 (and, for the epoch,            *)
(* EpochBoundedSmall) and one step replaced.                               *)
(***************************************************************************)
EXTENDS MCview

\* EpochView: a recovery forgets D's names only while D's epoch is 0.
\* Expected: a second recovery, after a power loss that drops a create,
\* serves the created name (CacheNeverWrong).
SecondRecoveryKeepsNames(d) ==
    IF dbCur.epoch >= 1
    THEN [d EXCEPT !.dent = dbCur.dent, !.complete = dbCur.complete]
    ELSE d

\* ESnapView: a population whose snapshot of the epoch is not 0 records
\* that D is empty. Expected: after a recovery a readdir populates D and
\* serves it as empty, while the backing has a name (CacheNeverWrong).
PopulateReadsEpochNumber(p) ==
    /\ IF ps[p].pc = "PD_commit" /\ ps[p].esnap >= 1
       THEN /\ At(p, "PD_commit")
            /\ Commit([dbCur EXCEPT !.dent = [x \in Names |-> NoRow],
                                    !.complete = TRUE], FALSE)
            /\ NoServe
            /\ Then(p, [ps[p] EXCEPT !.pc = "RD", !.snap = 0, !.esnap = 0,
                                     !.rdList = [x \in Names |-> NoObj]])
            /\ UnchangedBacking /\ UnchangedGuards /\ UNCHANGED stamp
       ELSE PDCommit(p)
    /\ F

\* The second way EpochSnapshotCurrent may fail (premise_epoch_snapshot_entry;
\* the first, a step that moves the epoch under a population, is
\* tristate_f4_restore_complete's): a population goes to its commit with the
\* snapshot its slot had. Expected: after a recovery it is not the epoch.
PopulateWithOldSnapshot(p) ==
    /\ At(p, "PD_read")
    /\ AfterSyscall(p, [ps[p] EXCEPT !.pc = "PD_commit", !.snap = seq,
                                     !.rdList = [x \in Names |->
                                                  IF x \in ENames THEN NoObj
                                                  ELSE bCur.names[x]]])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>
    /\ F

\* FSnapView: F's guard clock saturates at 1, and a snapshot taken there is
\* current ever after. Expected: a setattr moves the clock, a getattr's
\* statx of F, a dead mount's read, the dead connection goes, and the
\* getattr records the statx it has (FileExact). With a mapping, a store and
\* the last FORGET overtake it (mapping_clock), and with a capability a dead
\* mount's write overtakes a getxattr (cap_clock): CacheNeverWrong.
ClockSaturates(s) == fm.inflight = 0 /\ (fm.seq <= s \/ s >= 1)

\* IdleView: a slot whose last request was a sync point answers the next one
\* it can answer at once with an error, in a run with no mutation yet.
\* Expected: ReplyObservable.
SlotRemembersSync(old, r, v) ==
    [IdleProc EXCEPT
        !.rep = [v EXCEPT !.k = r.kind,
                          !.e = IF /\ old.pc = "idle" /\ muts = 0
                                   /\ old.rep.k = "sync"
                                THEN "EIO" ELSE @],
        !.rb = ~old.rb]

\* The start after a daemon crash, and after a power loss, that recovers.
Crashed == ~dbCur.clean /\ ~fm.reboot
Rebooted == ~dbCur.clean /\ fm.reboot
\* F's row recorded clean with the copy its held_inodes row has.
CopyRecorded(d) ==
    CloseRow(d, CHOOSE v \in dbCur.fKnown : TRUE, TRUE, TRUE)

\* CrashImageD, on the row a daemon crash leaves: recovery records the names
\* D's dirty row held as absent. Expected: CacheNeverWrong.
CrashedNamesAbsent(d) ==
    IF dbCur.dirty /\ Crashed
    THEN [d EXCEPT !.dent = [x \in Names |->
                               IF dbCur.dent[x] \in Objs THEN Absent
                               ELSE @[x]]]
    ELSE d

\* CrashImage, on the same: recovery takes F's first attributes for a
\* mutation's row that held some. Expected: CacheNeverWrong.
CrashedAttrsOld(d) ==
    IF dbCur.fDirty = "mut" /\ dbCur.fValid /\ Crashed
    THEN [d EXCEPT !.fValid = TRUE, !.fAttr = 0]
    ELSE d

\* CrashImage's fKnown: the late close of a mutation's row records the copy
\* of F's attributes it holds, from before the setattr. Expected:
\* CacheNeverWrong.
CrashedCopyRecorded(d) ==
    IF dbCur.fDirty = "mut" /\ dbCur.fKnown # {} /\ Crashed
    THEN CopyRecorded(d)
    ELSE LateCloseCode(d)

\* OptImage and DownImage, on what a power loss leaves: recovery keeps the
\* names of a dirty D. Expected: the power loss drops a create, and the name
\* is served (CacheNeverWrong).
RebootKeepsNames(d) ==
    IF dbCur.dirty /\ Rebooted
    THEN [d EXCEPT !.dent = dbCur.dent, !.complete = dbCur.complete]
    ELSE d

\* The same, with a dirty F's attributes. Expected: CacheNeverWrong.
RebootKeepsAttrs(d) ==
    IF dbCur.fDirty # "no" /\ Rebooted
    THEN [d EXCEPT !.fValid = dbCur.fValid, !.fAttr = dbCur.fAttr]
    ELSE d

\* OptImage's fKnown: the late close after a reboot records the copy.
\* Expected: LateCloseIsAClose.
RebootRecordsCopy(d) ==
    IF Rebooted /\ dbCur.fHeldMark /\ dbCur.fKnown # {}
    THEN CopyRecorded(d)
    ELSE LateCloseCode(d)

\* Uncarried: a start on another boot carries the rows the last run carried.
\* Expected: a create, an orderly stop, a start that carries D's row, a power
\* loss that drops the create, and the name is served (CacheNeverWrong).
RebootCarries == ~fm.newinst /\ ~DeadConnectionMayLive

\* The folds that need more than the access-time pair's requests, each under
\* the constants of view_bisect/MC_NAME_unfolded.cfg.

\* `rel`, kept only as FHides (NAME: mapping): the last FORGET of F takes any
\* release's statx for proof that no mapping stored since. Expected: the
\* attributes a store after a sync point left are recorded with no mark, and
\* a power loss may drop the store (CrashSafe).
AnyReleaseTrusted == fm.rel = 0

\* CrashImageE (dirs): recovery keeps the names of a dirty E. Expected: a
\* power loss drops a rename into E, and the name is served
\* (CacheNeverWrong).
RebootKeepsENames(d) ==
    IF dbCur.edirty /\ Rebooted
    THEN [d EXCEPT !.dent = [x \in Names |-> IF x \in ENames
                                            THEN dbCur.dent[x] ELSE @[x]]]
    ELSE d

\* CrashImageD's F dentry (born): recovery records present the name of F a
\* dirty D held absent. Expected: CacheNeverWrong.
CrashedAbsentPresent(d) ==
    IF dbCur.dirty /\ dbCur.fDent = "absent" /\ Crashed
    THEN [d EXCEPT !.fDent = "present"]
    ELSE d

\* CrashImage's F dentry (born): recovery records absent the name a dirty F
\* had, D being clean. Expected: CrashSafe.
CrashedPresentAbsent(d) ==
    IF ~dbCur.dirty /\ dbCur.fDirty = "mut" /\ dbCur.fDent = "present"
       /\ Crashed
    THEN [d EXCEPT !.fDent = "absent"]
    ELSE d

\* CrashImage's capability (cap): recovery keeps the capability a mutation's
\* row of F holds. Expected: a power loss drops the setattr that removed it,
\* and it is served absent (CacheNeverWrong).
RebootKeepsCap(d) ==
    IF CapForgetting(dbCur.fDirty) /\ Rebooted
    THEN [d EXCEPT !.fCap = dbCur.fCap]
    ELSE d

\* Uncarried after a remount (stop): a start over another instance of the
\* backing filesystem carries the rows the last run carried. Expected: the
\* remount drops the change a dirty row stands for, and the row is served
\* (CacheNeverWrong).
RemountCarries == ~fm.reboot /\ ~DeadConnectionMayLive

\* SlotsView, which forgets which slot is which (slots): slot p2's refresh of
\* F records what it read without asking the guard. Expected: p1's setattr
\* overtakes p2's getattr, which records the old attributes (TriState).
SecondSlotUnguarded(p) ==
    /\ At(p, "FG_rfill")
    /\ IF p = "p2"
       THEN /\ Commit(FAttrs(dbCur, ps[p], TRUE), FALSE)
            /\ UNCHANGED fm
       ELSE FillF(ps[p])
    /\ FReply(p, ps[p])
    /\ UnchangedBacking /\ UnchangedD /\ UNCHANGED <<servedWrong, stamp>>
    /\ F
=============================================================================
