\* SPDX-License-Identifier: MIT
----------------- MODULE admission_reservation_release -----------------
(* F983 (Main 491): coordinators whose own turns go through admission,   *)
(* charged at launch, completed, and released once the meter has counted *)
(* their spend. One window, no reset: the Claude week outlasts the       *)
(* incident of 2026-11-15, so a hold to the reset is a hold forever here. *)
(* The lag is abstract: `Age(t)` is the bounded lag passing after turn    *)
(* t completed, and a meter reading after it counts t's spend.            *)
EXTENDS Naturals, FiniteSets
CONSTANTS Coordinators, Paused, MaxTurns, Cost, Spend, Ceiling,
          Release, HoldPaused
VARIABLES phase, done, spent, meter, held, ended, aged
vars == <<phase, done, spent, meter, held, ended, aged>>
ASSUME /\ Paused \subseteq Coordinators /\ MaxTurns \in Nat
       /\ Cost \in Nat /\ Spend \in Nat /\ Spend <= Cost
       /\ Ceiling \in Nat /\ Release \in {"hold", "lag"}
       /\ HoldPaused \in BOOLEAN
Turns == Coordinators \X (1..MaxTurns)
(* A paused coordinator has unread messages and no drainer: its turn     *)
(* waits from the start and is never taken. HoldPaused is the quota held *)
(* for such waiting turns.                                               *)
PausedHold == IF HoldPaused THEN Cost * Cardinality(Paused) ELSE 0
Counted == meter + Cost * Cardinality(held) + PausedHold
Init == /\ phase = [c \in Coordinators |->
                       IF c \in Paused THEN "waiting" ELSE "idle"]
        /\ done = [c \in Coordinators |-> 0]
        /\ spent = 0 /\ meter = 0
        /\ held = {} /\ ended = {} /\ aged = {}
Request(c) ==
    /\ c \notin Paused /\ phase[c] = "idle" /\ done[c] < MaxTurns
    /\ phase' = [phase EXCEPT ![c] = "waiting"]
    /\ UNCHANGED <<done, spent, meter, held, ended, aged>>
(* admission.reserved_decision: the meter, every outstanding charge and  *)
(* the holds, plus this turn's envelope, under the ceiling.               *)
Reserve(c) ==
    /\ c \notin Paused /\ phase[c] = "waiting" /\ done[c] < MaxTurns
    /\ Counted + Cost <= Ceiling
    /\ phase' = [phase EXCEPT ![c] = "running"]
    /\ done' = [done EXCEPT ![c] = @ + 1]
    /\ held' = held \cup {<<c, done[c] + 1>>}
    /\ spent' = spent + Spend
    /\ UNCHANGED <<meter, ended, aged>>
Complete(c) ==
    /\ phase[c] = "running"
    /\ phase' = [phase EXCEPT ![c] = "idle"]
    /\ ended' = ended \cup {<<c, done[c]>>}
    /\ UNCHANGED <<done, spent, meter, held, aged>>
Age(t) ==
    /\ t \in ended \ aged
    /\ aged' = aged \cup {t}
    /\ UNCHANGED <<phase, done, spent, meter, held, ended>>
(* admission_reservations.Ledger.reconcile: a reading releases the        *)
(* charges of the turns that completed the lag before it ("lag"), at the  *)
(* next check, which reads the measurements; an expiry pass (NOT_READ)    *)
(* releases nothing.                                                      *)
(* Environment assumption: a reading after the lag counts the aged turns' *)
(* spend; it may count more (turns still running), never more than spent. *)
(* "hold" is the rule of 2026-11-15 for a pool with no measured coverage: *)
(* a completed charge is held to the window's end. Since F983 no          *)
(* production case takes it: a pool without a valid coverage entry, an    *)
(* unreadable file included, gets the assumed lag (release_evidence).     *)
ReadMeter ==
    /\ \E reading \in meter..spent :
        /\ reading >= Spend * Cardinality(aged)
        /\ meter' = reading
    /\ held' = IF Release = "lag" THEN held \ aged ELSE held
    /\ UNCHANGED <<phase, done, spent, ended, aged>>
Next == \/ ReadMeter
        \/ \E c \in Coordinators : Request(c) \/ Reserve(c) \/ Complete(c)
        \/ \E t \in Turns : Age(t)
Spec == /\ Init /\ [][Next]_vars
        /\ WF_vars(ReadMeter)
        /\ \A c \in Coordinators : WF_vars(Complete(c)) /\ SF_vars(Reserve(c))
        /\ \A t \in Turns : WF_vars(Age(t))
TypeOK == /\ phase \in [Coordinators -> {"idle", "waiting", "running"}]
          /\ done \in [Coordinators -> 0..MaxTurns]
          /\ held \subseteq Turns /\ ended \subseteq Turns
          /\ aged \subseteq ended /\ spent \in Nat /\ meter \in 0..spent
(* The spend admitted never passes the ceiling. *)
CeilingSafe == spent <= Ceiling
(* A turn fits when the spend so far leaves room for its envelope. A     *)
(* waiting turn of a coordinator that is not paused is admitted, or      *)
(* stops fitting because other turns spent the room.                     *)
FitTurnAdmitted == \A c \in Coordinators \ Paused :
    phase[c] = "waiting" ~> (phase[c] # "waiting" \/ spent + Cost > Ceiling)
=======================================================================
