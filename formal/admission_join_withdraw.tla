\* SPDX-License-Identifier: MIT
-------------------- MODULE admission_join_withdraw --------------------
(* F1100: the cleanup of a join to admission's waiting set that gave no  *)
(* answer, having written nothing, the entry K, or K's reservation held  *)
(* by the joiner (tools/agents/foreman.py:admission_join). A launcher    *)
(* told "refused" (exit 2) must never have K served: it may launch the   *)
(* job again. Another join may reserve K with no holder, and a starter   *)
(* may reserve and start it, while the joiner withdraws. Variant         *)
(* "tombstone" is the design: a decision that reserves K marks it        *)
(* served, and one withdraw transaction (`admission.py cancel K`) reads  *)
(* the mark. The other variants are known bugs. The argument and the     *)
(* variants: README-admission-join-withdraw.md.                          *)
EXTENDS Naturals
CONSTANTS Variant
VARIABLES k, marked, started, told, jpc, spc
vars == <<k, marked, started, told, jpc, spc>>
ASSUME Variant \in {"tombstone", "withdraw", "releaseFirst", "cancelFirst"}

(* k: "absent" (nothing written), "waiting", "free" (reserved, no        *)
(* holder), "mine" (reserved, held by the joiner), "theirs" (reserved,   *)
(* held by the starter), "completed" or "gone". marked: a decision      *)
(* reserved K. started: the job ran, or its start failed and the        *)
(* starter told its launcher. told: what the launcher heard from the    *)
(* joiner. jpc and spc: the joiner's and the starter's steps.           *)
TypeOK == /\ k \in {"absent", "waiting", "free", "mine", "theirs",
                    "completed", "gone"}
          /\ marked \in BOOLEAN
          /\ started \in BOOLEAN
          /\ told \in {"none", "refused", "waiting", "noAnswer"}
          /\ jpc \in {"join", "lost", "cancelled", "released", "done"}
          /\ spc \in {"idle", "starting", "done"}

Init == /\ k = "absent"
        /\ marked = FALSE
        /\ started = FALSE
        /\ told = "none"
        /\ jpc = "join"
        /\ spc = "idle"

(* The join's transaction, which then gives no answer. Its decision may *)
(* reserve K for the joiner, which marks it.                             *)
Join == /\ jpc = "join"
        /\ jpc' = "lost"
        /\ k' \in {"absent", "waiting", "mine"}
        /\ marked' = (k' = "mine")
        /\ UNCHANGED <<started, told, spc>>

(* Another caller's join: its walk reserves K for others.                *)
OtherJoin == /\ k = "waiting"
             /\ k' = "free"
             /\ marked' = TRUE
             /\ UNCHANGED <<started, told, jpc, spc>>

(* The starter's decide: K, waiting or reserved with no holder, is its   *)
(* own.                                                                  *)
Decide == /\ spc = "idle"
          /\ k \in {"waiting", "free"}
          /\ k' = "theirs"
          /\ marked' = TRUE
          /\ spc' = "starting"
          /\ UNCHANGED <<started, told, jpc>>

(* The starter starts what its decision gave it.                         *)
Start == /\ spc = "starting"
         /\ started' = TRUE
         /\ spc' = "done"
         /\ UNCHANGED <<k, marked, told, jpc>>

(* K's reservation goes after the start: released (a failed start, its  *)
(* holder's end) or completed.                                           *)
End == /\ spc = "done"
       /\ k = "theirs"
       /\ k' \in {"gone", "completed"}
       /\ UNCHANGED <<marked, started, told, jpc, spc>>

(* K waits, or is reserved with no holder or by the joiner: the withdraw *)
(* removes it.                                                           *)
Removable == k \in {"waiting", "free", "mine"}
(* K is gone or completed; no two arms of Withdraw overlap.              *)
Ended == k \in {"gone", "completed"}

(* What one withdraw transaction does to K.                              *)
Withdraw == /\ Variant \in {"tombstone", "withdraw"}
            /\ jpc = "lost"
            /\ CASE k = "theirs" ->
                      k' = k /\ marked' = marked /\ told' = "waiting"
                 [] Removable ->
                      k' = "gone" /\ marked' = FALSE /\ told' = "refused"
                 [] Variant = "tombstone" /\ Ended /\ marked ->
                      k' = k /\ marked' = marked /\ told' = "waiting"
                 [] OTHER ->
                      k' = k /\ marked' = marked /\ told' = "refused"
            /\ jpc' = "done"
            /\ UNCHANGED <<started, spc>>

(* The withdraw gives no answer, having committed or not.                *)
WithdrawLost == /\ Variant \in {"tombstone", "withdraw"}
                /\ jpc = "lost"
                /\ \/ UNCHANGED <<k, marked>>
                   \/ Removable /\ k' = "gone" /\ marked' = FALSE
                /\ told' = "noAnswer"
                /\ jpc' = "done"
                /\ UNCHANGED <<started, spc>>

(* `admission.py cancel` of the two-step variants: a waiting entry only. *)
Cancel == /\ \/ Variant = "cancelFirst" /\ jpc = "lost"
             \/ Variant = "releaseFirst" /\ jpc = "released"
          /\ k' = IF k = "waiting" THEN "gone" ELSE k
          /\ jpc' = IF Variant = "cancelFirst" THEN "cancelled" ELSE "done"
          /\ told' = IF Variant = "cancelFirst" THEN told ELSE "refused"
          /\ UNCHANGED <<marked, started, spc>>

(* `admission.py reservation-failed`: any open reservation, whoever      *)
(* holds it.                                                             *)
Release == /\ \/ Variant = "releaseFirst" /\ jpc = "lost"
              \/ Variant = "cancelFirst" /\ jpc = "cancelled"
           /\ k' = IF k \in {"free", "mine", "theirs"} THEN "gone" ELSE k
           /\ jpc' = IF Variant = "releaseFirst" THEN "released" ELSE "done"
           /\ told' = IF Variant = "releaseFirst" THEN told ELSE "refused"
           /\ UNCHANGED <<marked, started, spc>>

Next == \/ Join \/ OtherJoin \/ Decide \/ Start \/ End
        \/ Withdraw \/ WithdrawLost \/ Cancel \/ Release

Spec == Init /\ [][Next]_vars /\ WF_vars(Start)

(* A launcher told "refused" never has its job run.                      *)
RefusedNeverServed == told = "refused" => ~started

(* Nor does it leave K waiting or reserved.                              *)
RefusedWithdrawn == told = "refused" => k \in {"absent", "gone"}

(* A launcher told K waits has it started.                               *)
WaitingStarts == told = "waiting" ~> started
=============================================================================
