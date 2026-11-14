\* SPDX-License-Identifier: MIT
------------------- MODULE admission_meter_coverage -------------------
(* F949: conditional coverage, not a proof of an empirical lag bound.    *)
(* Costs are charged at launch; no window resets occur in this litmus.   *)
EXTENDS Naturals, Integers, FiniteSets, TLC
CONSTANTS Jobs, Ceiling, Cost, Lag, Horizon, Measured, Policy
VARIABLES now, charged, completed, held, meter
vars == <<now, charged, completed, held, meter>>
RECURSIVE Sum(_)
Sum(jobs) == IF jobs = {} THEN 0 ELSE
    LET job == CHOOSE job \in jobs : TRUE IN Cost + Sum(jobs \ {job})
Ended == {job \in charged : completed[job] >= 0}
Covered == IF Measured THEN
    {job \in Ended : completed[job] + Lag <= now} ELSE {}
Init == /\ now = 0 /\ charged = {} /\ held = {} /\ meter = 0
        /\ completed = [job \in Jobs |-> -1]
Launch(job) ==
    /\ job \in Jobs \ charged
    /\ meter + Sum(held) + Cost <= Ceiling
    /\ charged' = charged \cup {job} /\ held' = held \cup {job}
    /\ UNCHANGED <<now, completed, meter>>
Complete(job) ==
    /\ job \in charged \ Ended
    /\ completed' = [completed EXCEPT ![job] = now]
    /\ UNCHANGED <<now, charged, held, meter>>
ReadMeter ==
    /\ meter' \in meter..Sum(charged)
    (* Environment assumption: a measured bound really covers the spend. *)
    /\ meter' >= Sum(Covered)
    /\ held' = held \ (IF Policy = "trust-completion" THEN Ended ELSE Covered)
    /\ UNCHANGED <<now, charged, completed>>
Tick == /\ now < Horizon /\ now' = now + 1
        /\ UNCHANGED <<charged, completed, held, meter>>
Next == Tick \/ ReadMeter \/ \E job \in Jobs : Launch(job) \/ Complete(job)
Spec == Init /\ [][Next]_vars
CeilingSafe == Sum(charged) <= Ceiling
ReleaseSafe == charged \ held \subseteq Covered
UncertainHeld == ~Measured => held = charged
=======================================================================
