\* SPDX-License-Identifier: MIT
------------------------ MODULE admission_one_slot ------------------------
(* Simultaneous launches on a pool of one slot (F1241). Each launch is a *)
(* foreman.py process from its Launch on; its check is one transaction   *)
(* of admission's ledger, under its lock, so checks are one at a time. A *)
(* check that admits reserves the slot; one that refuses defers the job, *)
(* and the process lives on a while before it exits. The check counts    *)
(* the open reservations and, in Variant "procCount", every other live   *)
(* foreman.py process too, as tools/agents/admission.py:running_models   *)
(* reads /proc for it (each counted once with its reservation). Variant  *)
(* "ledger" is the design: a process counts only through the reservation *)
(* it holds, so one not yet admitted, or deferring, holds no slot, as    *)
(* formal/admission_waiting_set.tla:Slot has it. "procCount" is the      *)
(* known bug: three launches within a second on Yubaba each counted the  *)
(* other two and all deferred (Main's message 1111, seen live on         *)
(* 2026-11-25).                                                          *)
EXTENDS Naturals, FiniteSets

CONSTANTS Variant
ASSUME Variant \in {"ledger", "procCount"}

Launches == {1, 2, 3}
Limit == 1

(* phase: "new" before the launch, "launched" while its check is to      *)
(* come, then "admitted" or "refused", and "ended" once an admitted job  *)
(* is done. alive: the launches whose process runs. reserved: the open   *)
(* reservations, one per admitted job until it ends.                     *)
VARIABLES phase, alive, reserved
vars == <<phase, alive, reserved>>

TypeOK == /\ phase \in [Launches -> {"new", "launched", "admitted",
                                      "refused", "ended"}]
          /\ alive \subseteq Launches
          /\ reserved \subseteq Launches

Init == /\ phase = [i \in Launches |-> "new"]
        /\ alive = {}
        /\ reserved = {}

Launch(i) == /\ phase[i] = "new"
             /\ phase' = [phase EXCEPT ![i] = "launched"]
             /\ alive' = alive \cup {i}
             /\ UNCHANGED reserved

(* What launch i's check counts as holding the pool's slots.             *)
Counted(i) == reserved \cup (IF Variant = "procCount"
                             THEN alive \ {i} ELSE {})

Check(i) == /\ phase[i] = "launched"
            /\ IF Cardinality(Counted(i)) < Limit
               THEN /\ phase' = [phase EXCEPT ![i] = "admitted"]
                    /\ reserved' = reserved \cup {i}
               ELSE /\ phase' = [phase EXCEPT ![i] = "refused"]
                    /\ UNCHANGED reserved
            /\ UNCHANGED alive

(* A deferred job's process exits after it has written its deferral.     *)
Exit(i) == /\ phase[i] = "refused" /\ i \in alive
           /\ alive' = alive \ {i}
           /\ UNCHANGED <<phase, reserved>>

(* An admitted job runs, ends and releases its reservation.              *)
End(i) == /\ phase[i] = "admitted"
          /\ phase' = [phase EXCEPT ![i] = "ended"]
          /\ alive' = alive \ {i}
          /\ reserved' = reserved \ {i}

Next == \E i \in Launches : Launch(i) \/ Check(i) \/ Exit(i) \/ End(i)

Spec == Init /\ [][Next]_vars

(* No more jobs hold the slot than it has.                               *)
NoOverAdmit == Cardinality(reserved) <= Limit

(* Never none: once every launch has been checked, one was admitted.     *)
OneServed == (\A i \in Launches : phase[i] \notin {"new", "launched"})
                 => \E i \in Launches : phase[i] \in {"admitted", "ended"}
============================================================================
