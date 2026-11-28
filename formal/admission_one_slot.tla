\* SPDX-License-Identifier: MIT
------------------------ MODULE admission_one_slot ------------------------
(* Simultaneous launches on a pool of one slot (F1241). Each launch is a *)
(* foreman.py process from its Launch on; its check is one transaction   *)
(* of admission's ledger, under its lock, so checks are one at a time. A *)
(* launch is admitted by one of two paths: a join of the waiting set     *)
(* (a --detach launch), or a plain check (a run that may not wait,       *)
(* --no-defer or one a sweep starts), whose key its foreman keeps to     *)
(* itself. A check that admits reserves the slot; one that refuses       *)
(* defers the job, and the process lives on a while before it exits.     *)
(* The check counts the open reservations that hold a slot and, in       *)
(* Variant "procCount", every other live foreman.py process too, as      *)
(* tools/agents/admission.py:running_models reads /proc for it (each     *)
(* counted once with its reservation). Variant "ledger" is the design: a *)
(* process counts only through the reservation it holds or carries, so   *)
(* one not yet admitted, or deferring, holds no slot, as                 *)
(* formal/admission_waiting_set.tla:Slot has it, and a plain check's     *)
(* reservation holds the slot as a join's does (--hold-slot). Known      *)
(* bugs: "procCount", three launches within a second on Yubaba each      *)
(* counted the other two and all deferred (seen live 2026-11-25, row     *)
(* F1241); "checkNoHold", a plain check's reservation holds no slot, so  *)
(* its run counts nowhere (row F1241).                                   *)
(* Every counter of running foremen is such a check (F1260): Limit 1 for *)
(* a pool's concurrency, its one screen at a time and the pick's view of *)
(* them (admission.py:concurrency_refusal, screen_refusal, pick_view);   *)
(* Limit 2 for foreman's cap of Go jobs (foreman.py:GO_MAX_JOBS).        *)
EXTENDS Naturals, FiniteSets

CONSTANTS Variant, Limit
ASSUME Variant \in {"ledger", "procCount", "checkNoHold"}
ASSUME Limit \in {1, 2}

Launches == {1, 2, 3}

(* phase: "new" before the launch, "launched" while its check is to      *)
(* come, then "admitted" or "refused", and "ended" once an admitted job  *)
(* is done. path: how the launch is admitted, "join" or "check". alive:  *)
(* the launches whose process runs. reserved: the open reservations that *)
(* hold a slot, one per admitted job until it ends.                      *)
VARIABLES phase, path, alive, reserved
vars == <<phase, path, alive, reserved>>

TypeOK == /\ phase \in [Launches -> {"new", "launched", "admitted",
                                      "refused", "ended"}]
          /\ path \in [Launches -> {"join", "check"}]
          /\ alive \subseteq Launches
          /\ reserved \subseteq Launches

Init == /\ phase = [i \in Launches |-> "new"]
        /\ path \in [Launches -> {"join", "check"}]
        /\ alive = {}
        /\ reserved = {}

Launch(i) == /\ phase[i] = "new"
             /\ phase' = [phase EXCEPT ![i] = "launched"]
             /\ alive' = alive \cup {i}
             /\ UNCHANGED <<path, reserved>>

(* What launch i's check counts as holding the pool's slots.             *)
Counted(i) == reserved \cup (IF Variant = "procCount"
                             THEN alive \ {i} ELSE {})

(* Whether launch i's admission leaves a reservation that holds a slot.  *)
Holds(i) == Variant # "checkNoHold" \/ path[i] = "join"

Check(i) == /\ phase[i] = "launched"
            /\ IF Cardinality(Counted(i)) < Limit
               THEN /\ phase' = [phase EXCEPT ![i] = "admitted"]
                    /\ reserved' = IF Holds(i) THEN reserved \cup {i}
                                   ELSE reserved
               ELSE /\ phase' = [phase EXCEPT ![i] = "refused"]
                    /\ UNCHANGED reserved
            /\ UNCHANGED <<path, alive>>

(* A deferred job's process exits after it has written its deferral.     *)
Exit(i) == /\ phase[i] = "refused" /\ i \in alive
           /\ alive' = alive \ {i}
           /\ UNCHANGED <<phase, path, reserved>>

(* An admitted job runs, ends and releases its reservation.              *)
End(i) == /\ phase[i] = "admitted"
          /\ phase' = [phase EXCEPT ![i] = "ended"]
          /\ alive' = alive \ {i}
          /\ reserved' = reserved \ {i}
          /\ UNCHANGED path

Next == \E i \in Launches : Launch(i) \/ Check(i) \/ Exit(i) \/ End(i)

Spec == Init /\ [][Next]_vars

(* No more jobs run on the slot than it has, by either path.             *)
NoOverAdmit == Cardinality({i \in Launches : phase[i] = "admitted"})
                   <= Limit

(* Never none: once every launch has been checked, one was admitted.     *)
OneServed == (\A i \in Launches : phase[i] \notin {"new", "launched"})
                 => \E i \in Launches : phase[i] \in {"admitted", "ended"}

(* Never fewer: once every launch has been checked, as many were         *)
(* admitted as the limit allows (three launches never fall short of it). *)
Filled == (\A i \in Launches : phase[i] \notin {"new", "launched"})
              => Cardinality({i \in Launches :
                     phase[i] \in {"admitted", "ended"}}) >= Limit
============================================================================
