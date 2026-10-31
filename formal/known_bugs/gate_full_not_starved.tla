\* SPDX-License-Identifier: MIT
------------------------ MODULE gate_full_not_starved ------------------------
(***************************************************************************)
(* A full-budget invocation is admitted although light ones keep coming    *)
(* (the incident of 2026-10-31: seven gates waited with the host at a      *)
(* load of 6.4 on 8 cores). Gate 1 weighs the whole budget; gate 2 is a    *)
(* stream of light invocations: each time it ends, the next one begins     *)
(* (Again). flock has no FIFO (flock(2) promises none), so the model       *)
(* gives a waiter what the kernel can: weak fairness for every step, and   *)
(* strong fairness for a lock that is granted again and again (admission,  *)
(* and the unit a gate waits on), so that a stream can not starve a gate   *)
(* by bad luck at a lock alone.                                            *)
(* Expected: EveryGateEnds holds for gate 1.                               *)
(***************************************************************************)
EXTENDS MCgate

W21 == <<2, 1>>

\* The gates that begin again when they have ended.
Streams == {2}

\* The stream's next invocation: gate s as it was before reserve.
Again(s) ==
    /\ s \in Streams /\ pc[s] = "done"
    /\ pc' = [pc EXCEPT ![s] = "new"]
    /\ sc' = [sc EXCEPT ![s] = [idx |-> 0, got |-> {}, occ |-> {}, tgt |-> 0]]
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
=============================================================================
