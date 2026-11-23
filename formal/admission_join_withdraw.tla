\* SPDX-License-Identifier: MIT
-------------------- MODULE admission_join_withdraw --------------------
(* F1100: a job admission refuses joins its waiting set as entry K, in   *)
(* one transaction with the decision of the whole set                    *)
(* (tools/agents/foreman.py:admission_join). A join that gives no answer *)
(* may still have written: nothing, the entry K, or K's reservation held *)
(* by the joining foreman. Its launcher is told something, and a         *)
(* launcher told "refused" (exit 2) must never have K served: it may    *)
(* launch the job again.                                                 *)
(*                                                                       *)
(* While the joiner cleans up, other callers decide. Another join's walk *)
(* may reserve K for others (a reservation with no holder,               *)
(* tools/agents/admission_reservations.py:Ledger.unclaim), and the       *)
(* starter's decide reserves K, or claims that reservation, for itself  *)
(* in its own transaction (admission.py's decide). The starter then     *)
(* starts the job from what its decision gave it, and reads the ledger  *)
(* no more.                                                              *)
(*                                                                       *)
(* Variant "withdraw" is the design: one transaction (`admission.py      *)
(* cancel K`) removes K when it waits, or is reserved with no holder or  *)
(* with the joiner as holder, and the launcher is told "refused"; it     *)
(* leaves a K another process holds, which that process starts, and the  *)
(* launcher is told K waits (exit 4). A withdraw that gives no answer   *)
(* may or may not have committed, and the launcher is told no answer     *)
(* (exit 3), which claims nothing either way. "releaseFirst" releases    *)
(* K's reservation (`admission.py reservation-failed`, which fails it    *)
(* whoever holds it) and then cancels the waiting entry: the starter     *)
(* reserves K between the two. "cancelFirst" cancels and then releases:  *)
(* the starter reserves K before the cancel, which then misses it, and   *)
(* starts it after the release. One entry and one starter are enough     *)
(* for all of them.                                                      *)
EXTENDS Naturals
CONSTANTS Variant
VARIABLES k, started, told, jpc, spc
vars == <<k, started, told, jpc, spc>>
ASSUME Variant \in {"withdraw", "releaseFirst", "cancelFirst"}

(* k: "absent" (nothing written), "waiting", "free" (reserved, no        *)
(* holder), "mine" (reserved, held by the joiner), "theirs" (reserved,   *)
(* held by the starter) or "gone". started: the job ran. told: what the *)
(* launcher heard. jpc and spc: the joiner's and the starter's steps.    *)
TypeOK == /\ k \in {"absent", "waiting", "free", "mine", "theirs", "gone"}
          /\ started \in BOOLEAN
          /\ told \in {"none", "refused", "waiting", "noAnswer"}
          /\ jpc \in {"join", "lost", "cancelled", "released", "done"}
          /\ spc \in {"idle", "starting", "done"}

Init == /\ k = "absent"
        /\ started = FALSE
        /\ told = "none"
        /\ jpc = "join"
        /\ spc = "idle"

(* The join's transaction, which then gives no answer.                   *)
Join == /\ jpc = "join"
        /\ jpc' = "lost"
        /\ k' \in {"absent", "waiting", "mine"}
        /\ UNCHANGED <<started, told, spc>>

(* Another caller's join: its walk reserves K for others.                *)
OtherJoin == /\ k = "waiting"
             /\ k' = "free"
             /\ UNCHANGED <<started, told, jpc, spc>>

(* The starter's decide: K, waiting or reserved with no holder, is its   *)
(* own.                                                                  *)
Decide == /\ spc = "idle"
          /\ k \in {"waiting", "free"}
          /\ k' = "theirs"
          /\ spc' = "starting"
          /\ UNCHANGED <<started, told, jpc>>

(* The starter starts what its decision gave it.                         *)
Start == /\ spc = "starting"
         /\ started' = TRUE
         /\ spc' = "done"
         /\ UNCHANGED <<k, told, jpc>>

Withdraw == /\ Variant = "withdraw"
            /\ jpc = "lost"
            /\ IF k = "theirs"
                  THEN k' = k /\ told' = "waiting"
                  ELSE /\ k' = IF k = "absent" THEN "absent" ELSE "gone"
                       /\ told' = "refused"
            /\ jpc' = "done"
            /\ UNCHANGED <<started, spc>>

(* The withdraw gives no answer, having committed or not.                *)
WithdrawLost == /\ Variant = "withdraw"
                /\ jpc = "lost"
                /\ k' \in {k, IF k \in {"theirs", "absent"} THEN k
                              ELSE "gone"}
                /\ told' = "noAnswer"
                /\ jpc' = "done"
                /\ UNCHANGED <<started, spc>>

(* `admission.py cancel` of the two-step variants: a waiting entry only. *)
Cancel == /\ \/ Variant = "cancelFirst" /\ jpc = "lost"
             \/ Variant = "releaseFirst" /\ jpc = "released"
          /\ k' = IF k = "waiting" THEN "gone" ELSE k
          /\ jpc' = IF Variant = "cancelFirst" THEN "cancelled" ELSE "done"
          /\ told' = IF Variant = "cancelFirst" THEN told ELSE "refused"
          /\ UNCHANGED <<started, spc>>

(* `admission.py reservation-failed`: any reservation, whoever holds it. *)
Release == /\ \/ Variant = "releaseFirst" /\ jpc = "lost"
              \/ Variant = "cancelFirst" /\ jpc = "cancelled"
           /\ k' = IF k \in {"free", "mine", "theirs"} THEN "gone" ELSE k
           /\ jpc' = IF Variant = "releaseFirst" THEN "released" ELSE "done"
           /\ told' = IF Variant = "releaseFirst" THEN told ELSE "refused"
           /\ UNCHANGED <<started, spc>>

Next == \/ Join \/ OtherJoin \/ Decide \/ Start
        \/ Withdraw \/ WithdrawLost \/ Cancel \/ Release

Spec == Init /\ [][Next]_vars /\ WF_vars(Start)

(* A launcher told "refused" never has its job run.                      *)
RefusedNeverServed == told = "refused" => ~started

(* Nor does it leave K waiting or reserved.                              *)
RefusedWithdrawn == told = "refused" => k \in {"absent", "gone"}

(* A launcher told K waits has it started.                               *)
WaitingStarts == told = "waiting" ~> started
=============================================================================
