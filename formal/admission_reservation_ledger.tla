\* SPDX-License-Identifier: MIT
------------------ MODULE admission_reservation_ledger ------------------
(* Window-scoped accounting contract of Main 373-374. Cost is charged at *)
(* launch, as in the quota reference; spend after reset is outside that  *)
(* abstraction and needs a new-window charge in a streaming-cost model.  *)
EXTENDS Naturals, Integers, FiniteSets, TLC
CONSTANTS Jobs, Cost, Ceiling, WindowLength, Horizon, Policy
VARIABLES now, meter, actual, held, charged, completed, events
vars == <<now, meter, actual, held, charged, completed, events>>
ASSUME /\ IsFiniteSet(Jobs) /\ Cost \in [Jobs -> Nat]
       /\ Ceiling \in Nat /\ WindowLength \in Nat /\ Horizon \in Nat
RECURSIVE Sum(_)
Sum(jobs) == IF jobs = {} THEN 0 ELSE
    LET job == CHOOSE job \in jobs : TRUE IN Cost[job] + Sum(jobs \ {job})
Period == IF WindowLength = 0 THEN 1 ELSE WindowLength
Init == /\ now = 0 /\ meter = 0 /\ actual = 0
        /\ held = {} /\ charged = {} /\ completed = {} /\ events = {}
Reserve(job) ==
    /\ job \in Jobs \ charged
    /\ meter + Sum(held) + Cost[job] <= Ceiling
    /\ actual' = actual + Cost[job]
    /\ charged' = charged \cup {job}
    /\ held' = IF WindowLength = 0 THEN {} ELSE held \cup {job}
    /\ events' = IF WindowLength = 0 THEN events ELSE events \cup {job}
    (* Zero-window opportunities have no retained escrow. Their physical *)
    (* fit is checked at the instant, not from a stale prior opportunity. *)
    /\ meter' = IF WindowLength = 0 THEN actual' ELSE meter
    /\ UNCHANGED <<now, completed>>
Complete(job) ==
    /\ job \in charged \ completed
    /\ completed' = completed \cup {job}
    /\ UNCHANGED <<now, meter, actual, held, charged, events>>
ReadMeter ==
    /\ WindowLength > 0
    /\ meter' \in meter..actual
    /\ held' = IF Policy = "trust-newer" THEN held \ completed ELSE held
    /\ UNCHANGED <<now, actual, charged, completed, events>>
Tick ==
    /\ now < Horizon /\ now' = now + 1
    /\ IF now' % Period = 0 THEN
        /\ actual' = 0 /\ meter' = 0 /\ held' = {}
        /\ charged' = {} /\ completed' = {}
       ELSE UNCHANGED <<actual, meter, held, charged, completed>>
    /\ UNCHANGED events
Next == Tick \/ ReadMeter \/ \E job \in Jobs : Reserve(job) \/ Complete(job)
Spec == Init /\ [][Next]_vars /\ WF_vars(Tick)
TypeOK == /\ now \in 0..Horizon /\ meter \in Nat /\ actual \in Nat
          /\ held \subseteq Jobs /\ charged \subseteq Jobs
          /\ completed \subseteq Jobs /\ events \subseteq Jobs
CeilingSafe == actual <= Ceiling
UncertainHeld == WindowLength > 0 => held = charged
ZeroHoldsNothing == WindowLength = 0 => held = {}
Reported == held \subseteq events
TimeProgress == <> (now = Horizon)
=======================================================================
