\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------------ MODULE view_fold ------------------------------
(***************************************************************************)
(* Not the code: for each fold of MC.tla's View, a step that reads what    *)
(* the fold forgets, so that the fold merges states with different futures *)
(* (row F3063). MCview.tla's configurations keep what View folds, so they  *)
(* must find what such a step breaks: each view_fold_*.cfg here is         *)
(* view_bisect/MC_atime_small_unfolded.cfg, or for the two folds of the    *)
(* epoch MC_atime_small_epoch.cfg, with one step replaced.                 *)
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
\* that D is empty. Expected: after a recovery a create fails with EEXIST,
\* its re-resolve populates D, and the name reads absent (CacheNeverWrong).
PopulateReadsEpochNumber(p) ==
    /\ IF ps[p].pc = "PD_commit" /\ ps[p].esnap >= 1
       THEN /\ At(p, "PD_commit")
            /\ Commit([dbCur EXCEPT !.dent = [x \in Names |-> NoRow],
                                    !.complete = TRUE], FALSE)
            /\ Reply(p, ps[p], FailedReply(ps[p]))
            /\ UnchangedBacking /\ UnchangedGuards
            /\ UNCHANGED <<servedWrong, stamp>>
       ELSE PDCommit(p)
    /\ F

\* FSnapView: F's guard clock saturates at 1, and a snapshot taken there is
\* current ever after. Expected: a setattr moves the clock, a getattr's
\* statx of F, a dead mount's read, the dead connection goes, and the
\* getattr records the statx it has (FileExact).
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
=============================================================================
