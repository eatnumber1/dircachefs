\* SPDX-License-Identifier: MIT
------------------------------ MODULE admission ------------------------------
(***************************************************************************)
(* tools/agents/admission.py: whether a foreman job may start. A pool has  *)
(* a concurrency limit and one fact the meter makes true or false at any   *)
(* time: AtCeiling (the pool's use has reached admission.pool_target: the  *)
(* target less russ's reserve scaled by the time left, or the ramp target  *)
(* in the last ramp_hours). The rule: a job needs a free slot and a pool   *)
(* below its ceiling. Since F941 there is no burn budget and no burn       *)
(* exemption; the reservations and the chain's holds are in                *)
(* admission_reservation_ledger.tla and admission_chain_reference.tla, and *)
(* the refusals for live model_chain marks, stale readings, the API ledger *)
(* and every input that gives no answer are not modelled                   *)
(* (README-admission.md, Gaps).                                            *)
(* Admission decides at dispatch and never stops a job that runs.          *)
(*                                                                         *)
(* The check and the start are one step: foreman asks and starts in one    *)
(* claim, and the count of running jobs comes from /proc, so a starter     *)
(* that is still checking is already counted. The two gaps of the code,    *)
(* two starters refusing each other and a foreman in a lane sandbox        *)
(* (its own PID namespace) overshooting the limit, are row F531's and are  *)
(* not modelled here. README-admission.md maps the model to the code.      *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS Jobs, Limit

VARIABLES state, full, running, startedFull
vars == <<state, full, running, startedFull>>

States == {"idle", "running", "done", "refused"}

TypeOK ==
    /\ state \in [Jobs -> States]
    /\ full \in BOOLEAN
    /\ running \subseteq Jobs
    /\ startedFull \subseteq Jobs

Init ==
    /\ state = [j \in Jobs |-> "idle"]
    /\ full \in BOOLEAN
    /\ running = {}
    /\ startedFull = {}

\* The meter moves at any time.
MeterCeiling == /\ full' = ~full
                /\ UNCHANGED <<state, running, startedFull>>

Admits == /\ Cardinality(running) < Limit
          /\ ~full

\* One claim: the check and the start are a single step.
Claim(j) ==
    /\ state[j] = "idle"
    /\ IF Admits
          THEN /\ state' = [state EXCEPT ![j] = "running"]
               /\ running' = running \cup {j}
               /\ startedFull' = IF full THEN startedFull \cup {j}
                                         ELSE startedFull
          ELSE /\ state' = [state EXCEPT ![j] = "refused"]
               /\ UNCHANGED <<running, startedFull>>
    /\ UNCHANGED full

Finish(j) ==
    /\ state[j] = "running"
    /\ state' = [state EXCEPT ![j] = "done"]
    /\ running' = running \ {j}
    /\ UNCHANGED <<full, startedFull>>

\* A refused job asks again later (admission is asked again at the next
\* launch attempt).
Retry(j) ==
    /\ state[j] = "refused"
    /\ state' = [state EXCEPT ![j] = "idle"]
    /\ UNCHANGED <<full, running, startedFull>>

Next == \/ MeterCeiling
        \/ \E j \in Jobs : Claim(j) \/ Finish(j) \/ Retry(j)

Spec == Init /\ [][Next]_vars

(***************************************************************************)
(* Safety. The concurrency limit holds; no job started at the ceiling.     *)
(***************************************************************************)
WithinLimit == Cardinality(running) <= Limit
NothingStartsAtCeiling == startedFull = {}

(***************************************************************************)
(* Not a wall: a job is refused only for a full pool or a pool at its      *)
(* ceiling. This is a property of the refusal step (the pool may have a    *)
(* free slot again by the time the job retries).                           *)
(***************************************************************************)
RefusedOnlyWhenFull ==
    [][\A j \in Jobs :
           (state[j] = "idle" /\ state'[j] = "refused")
               => (Cardinality(running) >= Limit \/ full)]_vars

=============================================================================
