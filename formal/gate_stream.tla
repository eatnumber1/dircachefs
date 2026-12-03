\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------------- MODULE gate_stream -----------------------------
(***************************************************************************)
(* A stream of light invocations beside a full-budget one (the incident of *)
(* 2026-10-31: seven gates waited with the host at a load of 6.4 on 8      *)
(* cores). Gate 1 weighs the whole budget; gate 2 is a stream of light     *)
(* invocations: each time it ends, the next one begins (Again: a new       *)
(* process, so no thread of the last one's wait is left). A model with a   *)
(* fixed set of gates cannot say that a stream never ends; this one does,  *)
(* and EveryGateEnds says that gate 1 is admitted all the same. flock has  *)
(* no FIFO (flock(2) promises none), so the model gives the gates what the *)
(* kernel can: weak fairness for every step, and strong fairness for a     *)
(* lock that is granted again and again (admission, and each unit a gate   *)
(* waits on), so that bad luck at a lock alone is not what starves a gate. *)
(* MC_gate_stream.cfg: the gate as it is, which ends;                      *)
(* known_bugs/gate_full_starved.cfg: BugAdmitWhileWaiting, which does not. *)
(***************************************************************************)
EXTENDS MCgate

W21 == <<2, 1>>

\* The gates that begin again when they have ended.
Streams == {2}

\* The stream's next invocation: gate s as it was before reserve.
Again(s) ==
    /\ s \in Streams /\ pc[s] = "done"
    /\ pc' = [pc EXCEPT ![s] = "new"]
    /\ sc' = [sc EXCEPT ![s] = [idx |-> 0, got |-> {}, occ |-> {}, tgt |-> 0,
                                blk |-> {}, lkd |-> {}]]
    /\ cl' = [cl EXCEPT ![s] = [c |-> "none", sv |-> "none", more |-> 0,
                                skip |-> FALSE, timedOut |-> FALSE]]
    /\ sg' = [sg EXCEPT ![s] = [inst |-> FALSE, pend |-> FALSE,
                                lost |-> FALSE, n |-> 0]]
    /\ UNCHANGED <<refs, adm>>

StreamNext == \E s \in Sups : Step(s) \/ Outside(s) \/ Again(s)

StreamSpec ==
    /\ Init /\ [][StreamNext \/ Terminating]_vars
    /\ \A s \in Sups : WF_vars(Step(s) \/ Again(s))
    /\ \A s \in Sups : WF_vars(ClientExit(s))
    /\ \A s \in Sups : SF_vars(LockAdmission(s))
    /\ \A s \in Sups : SF_vars(WakeLock(s))
    /\ \A s \in Sups, u \in Units : SF_vars(ThreadLock(s, u))
=============================================================================
