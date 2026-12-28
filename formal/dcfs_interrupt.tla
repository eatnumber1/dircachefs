\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------------- MODULE dcfs_interrupt ---------------------------
EXTENDS dcfs_sync
(***************************************************************************)
(* FUSE_INTERRUPT (Phase 22; docs/design.md, "Cancellation"): an interrupt *)
(* arriving during a request (InterruptArrives) ends only work that the    *)
(* request can do without, a population under way (F3068). The request     *)
(* then gives what it has, or asks the backing filesystem for its one      *)
(* name: no request replies EINTR, as no wait on a local disk ends for a   *)
(* signal. After the interrupt it takes at most Run(kind) more backing     *)
(* syscalls (InterruptBound), and it eventually replies                    *)
(* (InterruptedReplies). The interruption points and the counting of steps *)
(* are in formal/README.md, "Timely interrupts", with the known bugs.      *)
(***************************************************************************)

\* (InterruptPcs, Sees and Proceeds are defined before At.)
AfterSyscallPcs == {"C_probe", "C_dstat", "C_rec", "U_dstat", "U3", "R_dstat",
                    "R_estat", "R3", "A_dstat", "A3", "EA_stat", "EA3"}

\* The kernel's FUSE_INTERRUPT for the request in slot p arrives, at any
\* moment while it is in flight, once (libfuse marks the request; a second
\* signal changes nothing). It changes nothing the code has acted on: the
\* request goes on until its next interruption point, if it has one. The
\* environment's step, not the daemon's (no `running`). (A slot is in flight
\* only while serving: a crash empties them, and the shutdown waits for them.)
CanArriveAnywhere(p) == Interrupts /\ ps[p].pc # "idle" /\ ~ps[p].intr
CanArrive(p) == CanArriveAnywhere(p)

\* The pcs whose step neither makes a backing syscall (Counted) nor is an
\* interruption point: no step from them reads `intr`.
QuietPcs ==
    {"LK", "RN_commit", "RD", "RDP_fill", "GA_fill", "C_rec",
     "C_fail", "U1", "U3", "U_fail", "U_wait", "R0", "R1", "R3",
     "R_fail", "R_fail2", "R_wait", "A3", "S2",
     "W_reply", "FR_fill",
     "FG_fill", "FG_rfill", "FG_wfill", "FS_end", "FC_rec", "FC_mark",
     "FC_fail", "FL_commit", "Y_reply", "EA3", "FX_fill"}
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
                   crashes, bStop>>

\* Whether a request that an interruption point stopped goes on to its reply.
\* known_bugs/interrupt_not_replied overrides it: it never replies.
InterruptReplies == TRUE

\* A population interrupted between two parts of the names. The reading waits
\* where it is (listing.tla), and D stays incomplete. Of the names it read, one
\* or more, each gets a row: some may be probed (on NFS) and are recorded, the
\* others are unknown, and a listing resolves each alone as it comes to it. A
\* readdir replies what is known, with no word that it is all (RDPartFrom); a
\* lookup's or a mutation's name is resolved alone.
\* (known_bugs/interrupted_listing_goes_on overrides WaitingListing.)
WaitingListing == 2
PDWaitsFrom(p, r) ==
    /\ LET ok == FillRecords(r)
           n == r.lk
           r2 == [r EXCEPT !.snap = 0, !.esnap = 0,
                           !.nsys = RecountedAt(r, ok),
                           !.rdList = [x \in Names |-> NoObj]]
       IN \E s \in IF ok THEN SUBSET NamesRead(r) ELSE {{}} :
          \E u \in IF ok THEN SUBSET {x \in NamesRead(r) \ s : dbCur.dent[x] = NoRow}
                   ELSE {{}} :
            LET new == [dbCur EXCEPT !.dent = [x \in Names |->
                          IF x \in s THEN r.rdList[x]
                          ELSE IF x \in u THEN Unknown ELSE dbCur.dent[x]]]
                state == ReadState(new, n)
                ans == FoundOrNeg(n, IF state \in Objs THEN state ELSE NoObj)
            IN /\ ok => \E x \in NamesRead(r) : new.dent[x] # NoRow
               /\ IF s \cup u # {} THEN Commit(new, FALSE) ELSE UnchangedDB
               /\ IF r.kind \in {"readdir", "readdirplus"}
                  THEN /\ NoServe
                       \* Not Then: finer than the code, so that the fairness
                       \* of another request's steps needs no order of arrival.
                       /\ Syscall(p, [r2 EXCEPT
                                        !.pc = "RD",
                                        !.attempts = IF ok THEN WaitingListing
                                                     ELSE @])
                  ELSE IF state = Unknown
                  THEN NoServe /\ Syscall(p, [r2 EXCEPT !.pc = "RN_probe"])
                  ELSE /\ Serve(ans)
                       /\ Then(p, [r2 EXCEPT !.pc = r.cont, !.res = ans,
                                             !.lk = None, !.cont = None])
    /\ UnchangedBacking /\ UnchangedGuards /\ UNCHANGED stamp

\* Not the code: a mutation that an interrupt ends with EINTR, before its
\* syscall or (BugInterruptAfterSyscall) after it, putting a rename's source
\* name back (the only resolved name the model keeps past phase 1), or without
\* its End.
MutationPcs == {"C_sys", "U_sys", "R_sys", "A_sys", "FC_sys", "FS_sys", "EA_sys"}
UndoRename(r, d) ==
    IF r.kind = "rename" THEN [d EXCEPT !.dent[r.n] = r.src] ELSE d
MutationInterrupted(p, r) ==
    /\ \/ BugInterruptAfterSyscall /\ r.pc \in AfterSyscallPcs
       \/ (BugInterruptUndo \/ BugInterruptLeaksGuard) /\ r.pc \in MutationPcs
    /\ LET mutating == r.mseq # 0
           undo == mutating /\ (BugInterruptUndo \/ r.pc \in AfterSyscallPcs)
       IN /\ IF BugInterruptLeaksGuard THEN UnchangedGuards
             ELSE IF mutating THEN EndMutationOf(r, r.kind \in EntriesKinds)
             ELSE IF r.pc = "FS_sys" THEN FEndMutation
             ELSE IF r.kind \in EKinds THEN EEndMutation
             ELSE UnchangedGuards
          /\ IF undo THEN Commit(UndoRename(r, dbCur), FALSE) ELSE UnchangedDB
    /\ Reply(p, r, Rep("EINTR", {}))
    /\ UnchangedBacking /\ UNCHANGED <<servedWrong, stamp>>

\* The request in slot p (slot state r) acts on its interrupt. Trace.tla also
\* takes it, after CanArrive, for an arrival and the act in one event
\* (T_Interrupt).
InterruptFrom(p, r) ==
    /\ InterruptReplies /\ mode = "up" /\ Free(p)
    /\ \/ AtInterruptionPoint(r) /\ (PDEndsFrom(p, r) \/ PDWaitsFrom(p, r))
       \/ MutationInterrupted(p, r)
    /\ UNCHANGED <<mode, muts, crashes, bStop>>

Interrupt(p) == Sees(ps[p]) /\ InterruptFrom(p, ps[p])

=============================================================================
