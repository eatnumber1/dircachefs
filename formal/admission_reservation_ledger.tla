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
(* A Lazy window (F1242), as OpenCode Go's five-hour one, is begun by    *)
(* its first request and ends a window later; until a request begins     *)
(* the next, its use is known to be zero (not `begun`), however many     *)
(* windows ago the last one ended, while the meter is read (its other    *)
(* windows, in production) less than a window ago: `since` counts the    *)
(* ticks since the meter was read, up to Period, whatever the window's   *)
(* age. The meter records no row of an unbegun window: `rowless` counts  *)
(* the window ends since the last reading of a begun one, up to 2.       *)
(* Policy "refuse-unbegun", production before F1242, refuses a window    *)
(* rowless for a whole window as a stale meter.                          *)
EXTENDS Naturals, Integers, FiniteSets, TLC
CONSTANTS Jobs, Cost, Ceiling, WindowLength, Horizon, Policy, UnknownJobs,
          Lazy
VARIABLES now, meter, actual, held, charged, completed, events, unbounded,
          unread, begun, age, rowless, since
vars == <<now, meter, actual, held, charged, completed, events, unbounded,
          unread, begun, age, rowless, since>>
ASSUME /\ IsFiniteSet(Jobs) /\ Cost \in [Jobs -> Nat]
       /\ Ceiling \in Nat /\ WindowLength \in Nat /\ Horizon \in Nat
       /\ UnknownJobs \subseteq Jobs /\ Lazy \in BOOLEAN
       /\ Lazy => WindowLength > 0
RECURSIVE Sum(_)
Sum(jobs) == IF jobs = {} THEN 0 ELSE
    LET job == CHOOSE job \in jobs : TRUE IN Cost[job] + Sum(jobs \ {job})
Period == IF WindowLength = 0 THEN 1 ELSE WindowLength
Init == /\ now = 0 /\ meter = 0 /\ actual = 0
        /\ held = {} /\ charged = {} /\ completed = {} /\ events = {}
        /\ unbounded = {} /\ unread = 0 /\ begun = ~Lazy /\ age = 0
        /\ rowless = 0 /\ since = 0
(* An unbegun Lazy window whose meter was not read within a window: its  *)
(* silence may be a dead meter, not a window not begun.                  *)
UnbegunUnread == Lazy /\ ~begun /\ since = Period
Reserve(job) ==
    /\ job \in Jobs \ charged
    /\ ~(Policy = "refuse-expired" /\ unread > 0)
    /\ (Policy = "admit-stale" \/ (unread < 2 /\ ~UnbegunUnread))
    /\ ~(Policy = "refuse-unbegun" /\ rowless = 2)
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
    (* The first request of an unbegun window begins it, with no use yet. *)
    /\ begun' = TRUE
    /\ age' = IF begun THEN age ELSE 0
    /\ UNCHANGED <<now, completed, unread, rowless, since>>
Complete(job) ==
    /\ job \in charged \ completed
    /\ completed' = completed \cup {job}
    /\ UNCHANGED <<now, meter, actual, held, charged, events, unbounded,
                   unread, begun, age, rowless, since>>
(* A reading of an unbegun window (its meter's other windows) says it is *)
(* at zero, but leaves no row of it.                                     *)
ReadMeter ==
    /\ WindowLength > 0
    /\ meter' \in meter..actual
    /\ held' = IF Policy = "trust-newer" THEN held \ completed ELSE held
    /\ unread' = 0 /\ since' = 0
    /\ rowless' = IF begun THEN 0 ELSE rowless
    /\ UNCHANGED <<now, actual, charged, completed, events, unbounded,
                   begun, age>>
(* A Lazy window ends Period ticks after it began (or, unbegun, after    *)
(* the last one ended); any other window at each multiple of Period.     *)
WindowEnds == IF Lazy THEN age + 1 = Period ELSE (now + 1) % Period = 0
Tick ==
    /\ now < Horizon /\ now' = now + 1
    /\ IF WindowEnds THEN
        /\ actual' = 0 /\ meter' = 0 /\ held' = {}
        /\ charged' = {} /\ completed' = {}
        /\ unread' = IF WindowLength > 0 /\ unread < 2 THEN unread + 1
                      ELSE unread
        /\ rowless' = IF WindowLength > 0 /\ rowless < 2 THEN rowless + 1
                       ELSE rowless
        /\ begun' = ~Lazy
       ELSE UNCHANGED <<actual, meter, held, charged, completed, unread,
                        begun, rowless>>
    /\ age' = IF Lazy /\ age + 1 < Period THEN age + 1 ELSE 0
    /\ since' = IF since < Period THEN since + 1 ELSE since
    /\ UNCHANGED <<events, unbounded>>
Next == Tick \/ ReadMeter \/ \E job \in Jobs : Reserve(job) \/ Complete(job)
Spec == Init /\ [][Next]_vars /\ WF_vars(Tick)
TypeOK == /\ now \in 0..Horizon /\ meter \in Nat /\ actual \in Nat
          /\ held \subseteq Jobs /\ charged \subseteq Jobs
          /\ completed \subseteq Jobs /\ events \subseteq Jobs
          /\ unbounded \subseteq UnknownJobs /\ unread \in 0..2
          /\ begun \in BOOLEAN /\ age \in 0..Period /\ rowless \in 0..2
          /\ since \in 0..Period
CeilingSafe == actual <= Ceiling
UncertainHeld == WindowLength > 0 => held = charged \ UnknownJobs
ZeroHoldsNothing == WindowLength = 0 => held = {}
Reported == held \subseteq events
UnboundedReported == charged \cap UnknownJobs \subseteq unbounded
MissingCostDoesNotRefuse == \A job \in UnknownJobs \ charged :
    unread < 2 /\ ~UnbegunUnread /\ meter + Sum(held) < Ceiling
        => ENABLED Reserve(job)
(* A known-cost job that fits is admitted, between a reset and the next  *)
(* reading too, unless a whole window passed with no reading.            *)
ResetDoesNotRefuse == \A job \in (Jobs \ charged) \ UnknownJobs :
    unread < 2 /\ ~UnbegunUnread /\ meter + Sum(held) + Cost[job] <= Ceiling
        => ENABLED Reserve(job)
(* A meter with no reading for a whole window is no answer, as in        *)
(* admission.new_window_readings: no job is admitted on it.              *)
StaleMeterRefuses == unread = 2 => \A job \in Jobs : ~ENABLED Reserve(job)
(* An unbegun window of a meter read less than a window ago is a known   *)
(* state, use zero: every known-cost job under the ceiling is admitted,  *)
(* however long ago the last window ended.                               *)
UnbegunIsKnown == Lazy /\ ~begun /\ unread < 2 /\ ~UnbegunUnread =>
    \A job \in (Jobs \ charged) \ UnknownJobs :
        Cost[job] <= Ceiling => ENABLED Reserve(job)
(* Its meter unread for a window, as admission._meter_read_within finds, *)
(* an unbegun window admits no job, whatever a Reserve did to its age.   *)
UnbegunStaleRefuses == UnbegunUnread =>
    \A job \in Jobs : ~ENABLED Reserve(job)
(* The witnesses MC_admission_reservation_ledger_lazy_stale.cfg and      *)
(* _lazy_unread.cfg violate these, so both stale states are reachable.   *)
MeterNeverStale == unread < 2
UnbegunReadWithinAWindow == ~UnbegunUnread
ConditionalCeilingSafe == charged \cap UnknownJobs = {} => CeilingSafe
TimeProgress == <> (now = Horizon)
=======================================================================
