\* SPDX-License-Identifier: MIT
------------------ MODULE admission_reservation_ledger ------------------
(* Window-scoped accounting contract of Main 373-374. Cost is charged at *)
(* launch, as in the quota reference; spend after reset is outside that  *)
(* abstraction and needs a new-window charge in a streaming-cost model.  *)
(* At a reset the new window's use is what was charged since (Main 448): *)
(* `expired` marks a reading of the ended window until the next one, and *)
(* Policy "refuse-expired", production before F966, refuses meanwhile.   *)
EXTENDS Naturals, Integers, FiniteSets, TLC
CONSTANTS Jobs, Cost, Ceiling, WindowLength, Horizon, Policy, UnknownJobs
VARIABLES now, meter, actual, held, charged, completed, events, unbounded,
          expired
vars == <<now, meter, actual, held, charged, completed, events, unbounded,
          expired>>
ASSUME /\ IsFiniteSet(Jobs) /\ Cost \in [Jobs -> Nat]
       /\ Ceiling \in Nat /\ WindowLength \in Nat /\ Horizon \in Nat
       /\ UnknownJobs \subseteq Jobs
RECURSIVE Sum(_)
Sum(jobs) == IF jobs = {} THEN 0 ELSE
    LET job == CHOOSE job \in jobs : TRUE IN Cost[job] + Sum(jobs \ {job})
Period == IF WindowLength = 0 THEN 1 ELSE WindowLength
Init == /\ now = 0 /\ meter = 0 /\ actual = 0
        /\ held = {} /\ charged = {} /\ completed = {} /\ events = {}
        /\ unbounded = {} /\ expired = FALSE
Reserve(job) ==
    /\ job \in Jobs \ charged
    /\ ~(Policy = "refuse-expired" /\ expired)
    /\ IF job \in UnknownJobs THEN
        /\ Policy # "refuse-unknown"
        /\ meter + Sum(held) < Ceiling
       ELSE meter + Sum(held) + Cost[job] <= Ceiling
    /\ actual' = actual + Cost[job]
    /\ charged' = charged \cup {job}
    /\ held' = IF WindowLength = 0 THEN {}
        ELSE IF job \in UnknownJobs THEN held ELSE held \cup {job}
    /\ events' = IF WindowLength = 0 \/ job \in UnknownJobs
        THEN events ELSE events \cup {job}
    /\ unbounded' = IF job \in UnknownJobs
        THEN unbounded \cup {job} ELSE unbounded
    (* Zero-window opportunities have no retained escrow. Their physical *)
    (* fit is checked at the instant, not from a stale prior opportunity. *)
    /\ meter' = IF WindowLength = 0 THEN actual' ELSE meter
    /\ UNCHANGED <<now, completed, expired>>
Complete(job) ==
    /\ job \in charged \ completed
    /\ completed' = completed \cup {job}
    /\ UNCHANGED <<now, meter, actual, held, charged, events, unbounded,
                   expired>>
ReadMeter ==
    /\ WindowLength > 0
    /\ meter' \in meter..actual
    /\ held' = IF Policy = "trust-newer" THEN held \ completed ELSE held
    /\ expired' = FALSE
    /\ UNCHANGED <<now, actual, charged, completed, events, unbounded>>
Tick ==
    /\ now < Horizon /\ now' = now + 1
    /\ IF now' % Period = 0 THEN
        /\ actual' = 0 /\ meter' = 0 /\ held' = {}
        /\ charged' = {} /\ completed' = {}
        /\ expired' = (WindowLength > 0)
       ELSE UNCHANGED <<actual, meter, held, charged, completed, expired>>
    /\ UNCHANGED <<events, unbounded>>
Next == Tick \/ ReadMeter \/ \E job \in Jobs : Reserve(job) \/ Complete(job)
Spec == Init /\ [][Next]_vars /\ WF_vars(Tick)
TypeOK == /\ now \in 0..Horizon /\ meter \in Nat /\ actual \in Nat
          /\ held \subseteq Jobs /\ charged \subseteq Jobs
          /\ completed \subseteq Jobs /\ events \subseteq Jobs
          /\ unbounded \subseteq UnknownJobs /\ expired \in BOOLEAN
CeilingSafe == actual <= Ceiling
UncertainHeld == WindowLength > 0 => held = charged \ UnknownJobs
ZeroHoldsNothing == WindowLength = 0 => held = {}
Reported == held \subseteq events
UnboundedReported == charged \cap UnknownJobs \subseteq unbounded
MissingCostDoesNotRefuse == \A job \in UnknownJobs \ charged :
    meter + Sum(held) < Ceiling => ENABLED Reserve(job)
(* A known-cost job that fits is admitted, between a reset and the next  *)
(* reading too.                                                          *)
ResetDoesNotRefuse == \A job \in (Jobs \ charged) \ UnknownJobs :
    meter + Sum(held) + Cost[job] <= Ceiling => ENABLED Reserve(job)
ConditionalCeilingSafe == charged \cap UnknownJobs = {} => CeilingSafe
TimeProgress == <> (now = Horizon)
=======================================================================
