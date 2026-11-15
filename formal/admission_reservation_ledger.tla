\* SPDX-License-Identifier: MIT
------------------ MODULE admission_reservation_ledger ------------------
(* Window-scoped accounting contract of Main 373-374. Cost is charged at *)
(* launch, as in the quota reference; spend after reset is outside that  *)
(* abstraction and needs a new-window charge in a streaming-cost model.  *)
(* At a reset the new window's use is what was charged since (Main 448): *)
(* `unread` counts the resets since the last reading, up to 2. Policy    *)
(* "refuse-expired", production before F966, refuses from the first. A   *)
(* reset a whole window ago or more (2) is a stale meter, which every    *)
(* policy refuses but "admit-stale", F966's model before Hamming's B2.   *)
EXTENDS Naturals, Integers, FiniteSets, TLC
CONSTANTS Jobs, Cost, Ceiling, WindowLength, Horizon, Policy, UnknownJobs
VARIABLES now, meter, actual, held, charged, completed, events, unbounded,
          unread
vars == <<now, meter, actual, held, charged, completed, events, unbounded,
          unread>>
ASSUME /\ IsFiniteSet(Jobs) /\ Cost \in [Jobs -> Nat]
       /\ Ceiling \in Nat /\ WindowLength \in Nat /\ Horizon \in Nat
       /\ UnknownJobs \subseteq Jobs
RECURSIVE Sum(_)
Sum(jobs) == IF jobs = {} THEN 0 ELSE
    LET job == CHOOSE job \in jobs : TRUE IN Cost[job] + Sum(jobs \ {job})
Period == IF WindowLength = 0 THEN 1 ELSE WindowLength
Init == /\ now = 0 /\ meter = 0 /\ actual = 0
        /\ held = {} /\ charged = {} /\ completed = {} /\ events = {}
        /\ unbounded = {} /\ unread = 0
Reserve(job) ==
    /\ job \in Jobs \ charged
    /\ ~(Policy = "refuse-expired" /\ unread > 0)
    /\ (Policy = "admit-stale" \/ unread < 2)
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
    /\ UNCHANGED <<now, completed, unread>>
Complete(job) ==
    /\ job \in charged \ completed
    /\ completed' = completed \cup {job}
    /\ UNCHANGED <<now, meter, actual, held, charged, events, unbounded,
                   unread>>
ReadMeter ==
    /\ WindowLength > 0
    /\ meter' \in meter..actual
    /\ held' = IF Policy = "trust-newer" THEN held \ completed ELSE held
    /\ unread' = 0
    /\ UNCHANGED <<now, actual, charged, completed, events, unbounded>>
Tick ==
    /\ now < Horizon /\ now' = now + 1
    /\ IF now' % Period = 0 THEN
        /\ actual' = 0 /\ meter' = 0 /\ held' = {}
        /\ charged' = {} /\ completed' = {}
        /\ unread' = IF WindowLength > 0 /\ unread < 2 THEN unread + 1
                      ELSE unread
       ELSE UNCHANGED <<actual, meter, held, charged, completed, unread>>
    /\ UNCHANGED <<events, unbounded>>
Next == Tick \/ ReadMeter \/ \E job \in Jobs : Reserve(job) \/ Complete(job)
Spec == Init /\ [][Next]_vars /\ WF_vars(Tick)
TypeOK == /\ now \in 0..Horizon /\ meter \in Nat /\ actual \in Nat
          /\ held \subseteq Jobs /\ charged \subseteq Jobs
          /\ completed \subseteq Jobs /\ events \subseteq Jobs
          /\ unbounded \subseteq UnknownJobs /\ unread \in 0..2
CeilingSafe == actual <= Ceiling
UncertainHeld == WindowLength > 0 => held = charged \ UnknownJobs
ZeroHoldsNothing == WindowLength = 0 => held = {}
Reported == held \subseteq events
UnboundedReported == charged \cap UnknownJobs \subseteq unbounded
MissingCostDoesNotRefuse == \A job \in UnknownJobs \ charged :
    unread < 2 /\ meter + Sum(held) < Ceiling => ENABLED Reserve(job)
(* A known-cost job that fits is admitted, between a reset and the next  *)
(* reading too, unless a whole window passed with no reading.            *)
ResetDoesNotRefuse == \A job \in (Jobs \ charged) \ UnknownJobs :
    unread < 2 /\ meter + Sum(held) + Cost[job] <= Ceiling
        => ENABLED Reserve(job)
(* A meter with no reading for a whole window is no answer, as in        *)
(* admission.new_window_readings: no job is admitted on it.              *)
StaleMeterRefuses == unread = 2 => \A job \in Jobs : ~ENABLED Reserve(job)
ConditionalCeilingSafe == charged \cap UnknownJobs = {} => CeilingSafe
TimeProgress == <> (now = Horizon)
=======================================================================
