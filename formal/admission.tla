\* SPDX-License-Identifier: MIT
------------------------------ MODULE admission ------------------------------
(***************************************************************************)
(* tools/agents/admission.py: whether a foreman job may start. Jobs        *)
(* are of two kinds, ordinary and deciding (a land-gating review). A pool  *)
(* has a concurrency limit and two facts the meter makes true or false at  *)
(* any time: OverBudget (the last six hours' burn plus the job's cost does *)
(* not fit the budget rate) and AtCeiling (the pool's use has reached its  *)
(* target less russ's reserve). The rule: a job needs a free slot and a    *)
(* pool below its ceiling; an ordinary job also needs a budget that fits.  *)
(* A deciding job skips the burn-rate refusal only, never the ceiling.     *)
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

CONSTANTS Jobs, Deciding, Limit

VARIABLES state, over, full, running, startedOver, startedFull
vars == <<state, over, full, running, startedOver, startedFull>>

States == {"idle", "running", "done", "refused"}
Ordinary == Jobs \ Deciding

TypeOK ==
    /\ state \in [Jobs -> States]
    /\ over \in BOOLEAN
    /\ full \in BOOLEAN
    /\ running \subseteq Jobs
    /\ startedOver \subseteq Jobs
    /\ startedFull \subseteq Jobs

Init ==
    /\ state = [j \in Jobs |-> "idle"]
    /\ over \in BOOLEAN
    /\ full \in BOOLEAN
    /\ running = {}
    /\ startedOver = {}
    /\ startedFull = {}

\* The meter moves at any time.
MeterBurn == /\ over' = ~over
             /\ UNCHANGED <<state, full, running, startedOver, startedFull>>
MeterCeiling == /\ full' = ~full
                /\ UNCHANGED <<state, over, running, startedOver,
                               startedFull>>

Admits(j) == /\ Cardinality(running) < Limit
             /\ ~full
             /\ (j \in Deciding \/ ~over)

\* One claim: the check and the start are a single step.
Claim(j) ==
    /\ state[j] = "idle"
    /\ IF Admits(j)
          THEN /\ state' = [state EXCEPT ![j] = "running"]
               /\ running' = running \cup {j}
               /\ startedOver' = IF over /\ j \in Ordinary
                                    THEN startedOver \cup {j} ELSE startedOver
               /\ startedFull' = IF full THEN startedFull \cup {j}
                                         ELSE startedFull
          ELSE /\ state' = [state EXCEPT ![j] = "refused"]
               /\ UNCHANGED <<running, startedOver, startedFull>>
    /\ UNCHANGED <<over, full>>

Finish(j) ==
    /\ state[j] = "running"
    /\ state' = [state EXCEPT ![j] = "done"]
    /\ running' = running \ {j}
    /\ UNCHANGED <<over, full, startedOver, startedFull>>

\* A refused job asks again later (admission is asked again at the next
\* launch attempt).
Retry(j) ==
    /\ state[j] = "refused"
    /\ state' = [state EXCEPT ![j] = "idle"]
    /\ UNCHANGED <<over, full, running, startedOver, startedFull>>

Next == \/ MeterBurn
        \/ MeterCeiling
        \/ \E j \in Jobs : Claim(j) \/ Finish(j) \/ Retry(j)

Spec == Init /\ [][Next]_vars

(***************************************************************************)
(* Safety. The concurrency limit holds; no job started at the ceiling; no  *)
(* ordinary job started while the budget did not fit. (A deciding job may  *)
(* start over budget: that is the exemption.)                              *)
(***************************************************************************)
WithinLimit == Cardinality(running) <= Limit
NothingStartsAtCeiling == startedFull = {}
OrdinaryNeverOverBudget == startedOver = {}

(***************************************************************************)
(* The exemption is not a hole, and not a wall: a deciding job is refused  *)
(* only for a full pool or a pool at its ceiling, never for the burn. This *)
(* is a property of the refusal step (the pool may have a free slot again  *)
(* by the time the job retries).                                           *)
(***************************************************************************)
DecidingRefusedOnlyWhenFull ==
    [][\A j \in Deciding :
           (state[j] = "idle" /\ state'[j] = "refused")
               => (Cardinality(running) >= Limit \/ full)]_vars

=============================================================================
