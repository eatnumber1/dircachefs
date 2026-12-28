\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------------- MODULE dcfs_interrupt ---------------------------
EXTENDS dcfs_sync
(***************************************************************************)
(* FUSE_INTERRUPT (Phase 22; docs/design.md, "Cancellation"): an interrupt *)
(* arriving during a request (InterruptArrives) ends only work that the    *)
(* request can do without: a listing that has an entry probes no further   *)
(* name (F3068), and replies what it has. No request replies EINTR, as no  *)
(* wait on a local disk ends for a                                         *)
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

\* A listing that is interrupted before it probes its next name, with an entry:
\* it replies what is known.
ListingEndsFrom(p, r) ==
    /\ KnownReplyFrom(p, r)
    /\ UnchangedBacking /\ UnchangedDB /\ UnchangedGuards /\ UNCHANGED stamp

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
    /\ \/ AtInterruptionPoint(r) /\ ListingEndsFrom(p, r)
       \/ MutationInterrupted(p, r)
    /\ UNCHANGED <<mode, muts, crashes, bStop>>

Interrupt(p) == Sees(ps[p]) /\ InterruptFrom(p, ps[p])

=============================================================================
