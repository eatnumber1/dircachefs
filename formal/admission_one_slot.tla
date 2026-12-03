\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------ MODULE admission_one_slot ------------------------
(* Simultaneous launches under a limit of Limit running jobs, one or two *)
(* (F1241, F1260). Each launch is a foreman.py process from its Launch   *)
(* on; its check is one transaction of admission's ledger, under its     *)
(* lock, so checks are one at a time. A launch is admitted by one of two *)
(* paths: a join of the waiting set (a --detach launch), or a plain      *)
(* check (a run that may not wait, --no-defer or one a sweep starts),    *)
(* whose key its foreman keeps to itself. A check that admits reserves   *)
(* the slot; one that refuses defers the job, and the process lives on a *)
(* while before it exits. The check counts the open reservations that    *)
(* hold a slot and, in Variant "procCount", every other live foreman.py  *)
(* process too, as tools/agents/admission.py:running_models reads /proc  *)
(* for it (each counted once with its reservation). Variant "ledger" is  *)
(* the design: a process counts only through the reservation it holds or *)
(* carries, so one not yet admitted, or deferring, holds no slot, and a  *)
(* plain check's reservation holds the slot as a join's does             *)
(* (--hold-slot). Known                                                  *)
(* bugs: "procCount", three launches within a second on Yubaba each      *)
(* counted the other two and all deferred (seen live 2026-11-25, row     *)
(* F1241); "checkNoHold", a plain check's reservation holds no slot, so  *)
(* its run counts nowhere (row F1241).                                   *)
(* Every counter of running foremen is such a check (F1260): Limit 1 for *)
(* a pool's concurrency, its one screen at a time and the pick's view of *)
(* them (admission.py:concurrency_refusal, screen_refusal, pick_view).   *)
(* Foreman's cap of Go jobs, Limit 2 (foreman.py:GO_MAX_JOBS), is judged *)
(* by the foreman after admission has reserved its run, outside the      *)
(* ledger's lock: in Variants "capAll" and "capOrdered" admission admits *)
(* every launch (no Go pool has a concurrency) and reserves it, and the  *)
(* Cap step then counts the other Go runs' open reservations. "capAll"   *)
(* counts every one, so three launches reserved at once each count the   *)
(* other two and all are refused (a known bug, row F1260); "capOrdered", *)
(* the design, counts only those reserved before the launch's own, so    *)
(* the first Limit reserved are admitted. A refused run fails its key    *)
(* after its Cap (Fail), as foreman's cleanup does.                      *)
EXTENDS Naturals, FiniteSets, Sequences

CONSTANTS Variant, Limit
ASSUME Variant \in {"ledger", "procCount", "checkNoHold", "capAll",
                    "capOrdered"}
ASSUME Limit \in {1, 2}

Launches == {1, 2, 3}

(* Whether the limit is foreman's cap, judged after the reservation.     *)
Capped == Variant \in {"capAll", "capOrdered"}

(* phase: "new" before the launch, "launched" while its check is to      *)
(* come, "held" while a capped launch's reservation awaits its Cap, then *)
(* "admitted" or "refused", and "ended" once an admitted job is done.    *)
(* path: how the launch is admitted, "join" or "check". alive: the       *)
(* launches whose process runs. reserved: the open reservations that     *)
(* hold a slot. order: the launches in the order of their reservations   *)
(* (the number the ledger gives each under its lock, not the clock),     *)
(* which a reservation keeps once made.                                  *)
VARIABLES phase, path, alive, reserved, order
vars == <<phase, path, alive, reserved, order>>

TypeOK == /\ phase \in [Launches -> {"new", "launched", "held",
                                      "admitted", "refused", "ended"}]
          /\ path \in [Launches -> {"join", "check"}]
          /\ alive \subseteq Launches
          /\ reserved \subseteq Launches
          /\ order \in Seq(Launches)

Init == /\ phase = [i \in Launches |-> "new"]
        /\ path \in [Launches -> {"join", "check"}]
        /\ alive = {}
        /\ reserved = {}
        /\ order = <<>>

Launch(i) == /\ phase[i] = "new"
             /\ phase' = [phase EXCEPT ![i] = "launched"]
             /\ alive' = alive \cup {i}
             /\ UNCHANGED <<path, reserved, order>>

(* What launch i's check counts as holding the pool's slots.             *)
Counted(i) == reserved \cup (IF Variant = "procCount"
                             THEN alive \ {i} ELSE {})

(* Whether launch i's admission leaves a reservation that holds a slot.  *)
Holds(i) == Variant # "checkNoHold" \/ path[i] = "join"

Check(i) == /\ phase[i] = "launched"
            /\ IF Capped
               THEN /\ phase' = [phase EXCEPT ![i] = "held"]
                    /\ reserved' = reserved \cup {i}
                    /\ order' = Append(order, i)
               ELSE /\ IF Cardinality(Counted(i)) < Limit
                       THEN /\ phase' = [phase EXCEPT ![i] = "admitted"]
                            /\ reserved' = IF Holds(i)
                                           THEN reserved \cup {i}
                                           ELSE reserved
                       ELSE /\ phase' = [phase EXCEPT ![i] = "refused"]
                            /\ UNCHANGED reserved
                    /\ UNCHANGED order
            /\ UNCHANGED <<path, alive>>

(* Whether j's reservation was made before i's.                          *)
Before(j, i) == \E a, b \in 1..Len(order) :
                    a < b /\ order[a] = j /\ order[b] = i

(* What launch i's Cap counts as the Go jobs running beside it.          *)
CapCounted(i) == IF Variant = "capAll" THEN reserved \ {i}
                 ELSE {j \in reserved : Before(j, i)}

Cap(i) == /\ phase[i] = "held"
          /\ phase' = [phase EXCEPT ![i] =
                          IF Cardinality(CapCounted(i)) < Limit
                          THEN "admitted" ELSE "refused"]
          /\ UNCHANGED <<path, alive, reserved, order>>

(* A refused run's cleanup fails the key its check reserved.             *)
Fail(i) == /\ phase[i] = "refused" /\ i \in reserved
           /\ reserved' = reserved \ {i}
           /\ UNCHANGED <<phase, path, alive, order>>

(* A deferred job's process exits after it has written its deferral and  *)
(* failed its key.                                                       *)
Exit(i) == /\ phase[i] = "refused" /\ i \in alive /\ i \notin reserved
           /\ alive' = alive \ {i}
           /\ UNCHANGED <<phase, path, reserved, order>>

(* An admitted job runs, ends and releases its reservation.              *)
End(i) == /\ phase[i] = "admitted"
          /\ phase' = [phase EXCEPT ![i] = "ended"]
          /\ alive' = alive \ {i}
          /\ reserved' = reserved \ {i}
          /\ UNCHANGED <<path, order>>

Next == \E i \in Launches : \/ Launch(i) \/ Check(i) \/ Cap(i)
                            \/ Fail(i) \/ Exit(i) \/ End(i)

Spec == Init /\ [][Next]_vars

(* No more jobs run than the limit allows, by either path.               *)
NoOverAdmit == Cardinality({i \in Launches : phase[i] = "admitted"})
                   <= Limit

(* Whether every launch has been judged.                                 *)
Judged == \A i \in Launches : phase[i] \notin {"new", "launched", "held"}

(* Never none: once every launch has been judged, one was admitted.      *)
OneServed == Judged => \E i \in Launches : phase[i] \in {"admitted", "ended"}

(* Never fewer: once every launch has been judged, as many were admitted *)
(* as the limit allows (three launches never fall short of it).          *)
Filled == Judged => Cardinality({i \in Launches :
                        phase[i] \in {"admitted", "ended"}}) >= Limit
============================================================================
