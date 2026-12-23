\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------------- MODULE dcfs_borndirty ---------------------------
EXTENDS dcfs_atime
(***************************************************************************)
(* Born-dirty create (step 23.11; docs/design.md, "Phase 3"). F may not   *)
(* exist yet: `fcreate` creates it under its name in D. Its phase 1 is    *)
(* D's (BeginCreate: F's name and D's attributes unknown, D dirty, *)
(* kSync unless D is durably dirty); then the syscall; then              *)
(* RecordNewChild: a probe, and phase 3, ONE transaction at      *)
(* normal durability inserting F's row (its attributes, if F's guard      *)
(* allows), F's dentry in D (if the mutation Owns D) and F's dirty mark.  *)
(* So every database state a crash may leave has F's row with its mark,  *)
(* or no row: F's row is born dirty, and counts as durably dirty from     *)
(* then on (fm.durable: Context::dirty.durable), so that BeginWriting (the *)
(* model's fset) needs no fsync. `flookup`, a lookup of F's name          *)
(* (ResolveName, RecordChild; it stands for a listing of D too), *)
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
            /\ fm' = Written(fm)
       ELSE /\ UNCHANGED <<bCur, bSeq, stamp, fm>>
            /\ AfterSyscall(p, [ps[p] EXCEPT !.pc = "FC_fail",
                                             !.eff = "EEXIST"])
    /\ UnchangedDB /\ UnchangedD /\ UNCHANGED servedWrong

\* RecordNewChild's snapshot and probe (one step, as ResolveProbe). Then
\* D's statx (FC_dstat), with the mutation in flight.
FCProbe(p) ==
    /\ At(p, "FC_probe")
    /\ \E bad \in BadTimeChoices :
         AfterSyscall(p, [ps[p] EXCEPT !.pc = "FC_dstat", !.fsnap = fm.seq,
                                       !.rdVer = bCur.f, !.rdBad = bad])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>

\* D's statx in phase 3, read into rdDVer and rdDBad (F's are rdVer's).
FCDStat(p) ==
    /\ At(p, "FC_dstat")
    /\ \E bad \in BadTimeChoices :
         AfterSyscall(p, [ps[p] EXCEPT !.pc = "FC_rec", !.rdDVer = bCur.ver,
                                       !.rdDBad = bad])
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>
\* D's attributes as the create's phase 3 records them: Phase3DAttrs of
\* what FC_dstat read.
FCDAttrs(d, r) ==
    Phase3DAttrs(d, [r EXCEPT !.rdVer = r.rdDVer, !.rdBad = r.rdDBad])
\* Phase 3 (RecordNewChild's transaction): the row (upserted: a fill may
\* have inserted it), its attributes if F's guard allows, the dentry if
\* Owns(D), D's attributes as its statx read them if Owns(D) (FCDAttrs),
\* and the mark; then Mutation::End. F is durably dirty from then
\* on only if this transaction inserted the row (BornHere: UpsertInode
\* says so): a row a fill inserted before may have had its mark cleared by
\* a sync point meanwhile, and a crash may still leave it so, clean.
\* With Phase3Split, the mark is a second transaction (FC_mark).
BornHere(r) == ~dbCur.fRow
FCRec(p) ==
    /\ At(p, "FC_rec")
    /\ LET r == ps[p]
           ok == CanFillF(r.fsnap) /\ TimeRecordable(r)
           row == FCDAttrs([FAttrs(dbCur, r, ok)
                               EXCEPT !.fRow = TRUE,
                                      !.fDent = IF Owns(r) THEN "present"
                                                ELSE @], r)
       IN IF Phase3Split
          THEN /\ Commit(row, FALSE)
               /\ Then(p, [r EXCEPT !.pc = "FC_mark",
                                     !.fheld = BornHere(r)])
               /\ UNCHANGED <<seq, inflight, eseq, durableD, ge, fm>>
          ELSE /\ Commit([row EXCEPT !.fDirty = "mut",
                                     !.carried = TouchRow(@, "F")], FALSE)
               /\ seq' = seq + 1 /\ inflight' = inflight - 1
               /\ eseq' = eseq + 1
               /\ fm' = [fm EXCEPT !.durable = @ \/ (BornDurable
                                                     /\ BornHere(r))]
               /\ UNCHANGED <<durableD, ge>>
               /\ FReply(p, r)
    /\ UnchangedBacking /\ UNCHANGED <<servedWrong, stamp>>
FCMark(p) ==
    /\ At(p, "FC_mark")
    /\ Commit([dbCur EXCEPT !.fDirty = "mut",
                            !.carried = TouchRow(@, "F")], FALSE)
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
    /\ \E bad \in BadTimeChoices :
         ps' = [ps EXCEPT ![p] = [r EXCEPT !.pc = "FL_commit", !.snap = seq,
                                           !.fsnap = fm.seq,
                                           !.rdLink = bCur.fn,
                                           !.rdVer = bCur.f,
                                           !.rdCap = bCur.fc,
                                           !.rdBad = bad]]
    /\ UNCHANGED running
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards
    /\ UNCHANGED <<servedWrong, stamp>>
\* ... then ResolveName's transaction: if F is absent, a negative dentry
\* (if D's guard allows); else RecordChild: F's row upserted, its
\* attributes recorded or unknown (ChildFilled; kept unknown while F is
\* held, FAttrs), born dirty if new and FillMarks says so, and the dentry
\* if D's guard allows.
\* (F1555: RecordChild's RecordXattrs records F's security.capability as
\* the probe read it wherever F's fill guard allows (`childOk`: CanFill,
\* child_ok in dcfs/backing.cc), whatever D's guard, a writable open of
\* F or the probe's times, unless a dead mount's writable open of F is
\* adopted (CapFillable): then MarkXattrsUnknown. Without CapModelled the
\* record stays as it is. known_bugs/adopted_populate_cap_recorded
\* overrides it.)
ChildCapCode(r, childOk) ==
    IF ~CapModelled THEN dbCur.fCap
    ELSE IF ~CapFillable THEN "unknown"
    ELSE IF ~childOk THEN dbCur.fCap
    ELSE IF r.rdCap THEN "present" ELSE "absent"
ChildCap(r, childOk) == ChildCapCode(r, childOk)
FLCommit(p) ==
    /\ At(p, "FL_commit")
    /\ LET r == ps[p]
           dirOk == CanFill(r.snap)
           filled == ChildFilled(dirOk,
                                 CanFillF(r.fsnap) /\ TimeRecordable(r))
           mark == IF FillMarks(~dbCur.fRow, dirOk) THEN "mut"
                   ELSE dbCur.fDirty
       IN /\ IF ~r.rdLink
             THEN /\ IF dirOk THEN Commit([dbCur EXCEPT !.fDent = "absent"],
                                          FALSE)
                     ELSE UnchangedDB
                  /\ UNCHANGED fm
             ELSE /\ Commit([FAttrs(dbCur, r, filled)
                                 EXCEPT !.fRow = TRUE,
                                        !.fDirty = mark,
                                        !.carried = IF dbCur.fRow THEN @
                                                    ELSE TouchRow(@, "F"),
                                        !.fDent = IF dirOk THEN "present"
                                                  ELSE @,
                                        !.fCap = ChildCap(r,
                                                     CanFillF(r.fsnap))],
                                    FALSE)
                  /\ fm' = [fm EXCEPT !.lost = IF filled /\ fm.held = 0
                                                 THEN FALSE ELSE @]
          /\ FReply(p, r)
    /\ UnchangedBacking /\ UnchangedD /\ UNCHANGED <<servedWrong, stamp>>

=============================================================================
