\* SPDX-License-Identifier: MIT
-------------------- MODULE admission_quota_reference --------------------
(* P1/P2 bounded intent oracle, not an online production scheduler.        *)
(* All input arrivals are known to this exhaustive reference.             *)
EXTENDS Naturals, Integers, FiniteSets, TLC
CONSTANTS Jobs, Pools, Horizon, Arrival, Eligible, Depends, Duration, Cost,
          WindowLength, Ceiling, Slots, Priority, Policy
VARIABLES now, starts, routes, plan, dispatchedPriority
vars == <<now, starts, routes, plan, dispatchedPriority>>

ASSUME /\ IsFiniteSet(Jobs) /\ IsFiniteSet(Pools) /\ Pools # {}
       /\ Horizon \in Nat \ {0}
       /\ Arrival \in [Jobs -> Nat]
       /\ Eligible \in [Jobs -> SUBSET Pools]
       /\ Depends \in [Jobs -> SUBSET Jobs]
       /\ Duration \in [Jobs -> Nat \ {0}]
       /\ Cost \in [Jobs -> [Pools -> Nat]]
       /\ WindowLength \in [Pools -> Nat]
       /\ Ceiling \in [Pools -> Nat] /\ Slots \in [Pools -> Nat]
       /\ Priority \in [Jobs -> 1..3]

Times == 0..(Horizon - 1)
(* Zero is an instantaneous supply opportunity at each modeled instant,   *)
(* not a five-hour or one-hour default disguised as a special pool kind.  *)
Epoch(pool, time) == IF WindowLength[pool] = 0 THEN time
    ELSE time \div WindowLength[pool]
WindowKeys == {<<pool, Epoch(pool, time)>> : pool \in Pools, time \in Times}
Schedules == [Jobs -> [at : {-1} \cup Times, pool : Pools]]
(* A route may debit several simultaneous meters (Main 387). Fixtures    *)
(* override this operator for co-drawn pools; the default is one pool.    *)
Draws(job, route) == {route}
Scheduled(schedule) == {job \in Jobs : schedule[job].at >= 0}
RECURSIVE Closure(_, _)
Closure(job, seen) == IF job \in seen THEN {} ELSE {job} \cup
    UNION {Closure(dep, seen \cup {job}) : dep \in Depends[job]}
Min(values) == CHOOSE value \in values :
    \A other \in values : value <= other
EffectivePriority(job) == Min({Priority[owner] : owner \in
    {owner \in Jobs : starts[owner] = -1 /\ job \in Closure(owner, {})}}
    \cup {Priority[job]})
(* What dispatch records. Known bug "no-inherit": a job launches at its    *)
(* own priority, not that of the pending work that waits on it.            *)
DispatchPriority(job) == IF Policy = "no-inherit" THEN Priority[job]
    ELSE EffectivePriority(job)
(* The check's own derivation, independent of dispatch: walk up from the   *)
(* job through the jobs that depend on it, not down from each owner.       *)
RECURSIVE Upstream(_, _)
Upstream(job, seen) == {job} \cup UNION {Upstream(other, seen \cup {job}) :
    other \in {other \in Jobs \ (seen \cup {job}) : job \in Depends[other]}}
InheritedPriority(job) == Min({Priority[owner] : owner \in
    {owner \in Upstream(job, {}) : starts[owner] = -1}} \cup {Priority[job]})
RECURSIVE Sum(_, _)
Sum(values, domain) == IF domain = {} THEN 0 ELSE
    LET job == CHOOSE job \in domain : TRUE IN
        values[job] + Sum(values, domain \ {job})
Spent(schedule, pool, epoch) ==
    Sum([job \in Jobs |-> Cost[job][pool]],
        {job \in Scheduled(schedule) :
            /\ pool \in Draws(job, schedule[job].pool)
            /\ Epoch(pool, schedule[job].at) = epoch})
Occupants(schedule, pool, time) == {job \in Scheduled(schedule) :
    /\ pool \in Draws(job, schedule[job].pool)
    /\ schedule[job].at <= time
    /\ time < schedule[job].at + Duration[job]}
Feasible(schedule) ==
    /\ \A job \in Scheduled(schedule) :
        /\ Arrival[job] <= schedule[job].at
        /\ schedule[job].pool \in Eligible[job]
        /\ Draws(job, schedule[job].pool) \subseteq Pools
        /\ schedule[job].pool \in Draws(job, schedule[job].pool)
        /\ \A dep \in Depends[job] :
            /\ dep \in Scheduled(schedule)
            /\ schedule[dep].at + Duration[dep] <= schedule[job].at
    /\ \A key \in WindowKeys :
        Spent(schedule, key[1], key[2]) <= Ceiling[key[1]]
    /\ \A pool \in Pools, time \in Times :
        Cardinality(Occupants(schedule, pool, time)) <= Slots[pool]
FeasibleSchedules == {schedule \in Schedules : Feasible(schedule)}

(* An independent, cross-pool witness of avoidable waste. Rearranging      *)
(* eligible routes and whole prerequisite chains is allowed. Feasibility  *)
(* reads physical inputs, never the candidate's admission predicates.     *)
Dominates(other, schedule) ==
    /\ \A key \in WindowKeys :
        Spent(other, key[1], key[2]) >= Spent(schedule, key[1], key[2])
    /\ \E key \in WindowKeys :
        Spent(other, key[1], key[2]) > Spent(schedule, key[1], key[2])
ConservingSchedules == {schedule \in FeasibleSchedules :
    ~\E other \in FeasibleSchedules : Dominates(other, schedule)}
Max(values) == CHOOSE value \in values :
    \A other \in values : value >= other
(* F970: a job's stage, 1 to 5, orders work of one priority by what is    *)
(* left to land it: 1 is the nearest landing. Fixtures override this      *)
(* operator as they do Draws; the default puts every job at one stage.    *)
Stage(job) == 1
(* Temporary three-rank priority input; no class shares or bypass. Each   *)
(* requested job counts once; dependency launches are physically required *)
(* to obtain its utility, not separately promoted class-1 rewards. Each   *)
(* priority is a band of five digits, one a stage (Main: the exponent is  *)
(* (3 - P) * 5 + (5 - Stage)), so a stage never outranks a priority.      *)
Digit(job, staged) == (3 - Priority[job]) * 5
    + IF staged THEN 5 - Stage(job) ELSE 0
(* The power is the digit's rank among the digits the jobs have: the same *)
(* order as the digit itself, without TLC's overflow at 6 ^ 14 (captured  *)
(* in docs/plan/notes/f970-stage-utility/captures/                        *)
(* stage-power-overflow.log, with the digit itself as the power).         *)
Rank(job, staged) == Cardinality({Digit(other, staged) : other \in Jobs}
    \cap 0..(Digit(job, staged) - 1))
Score(schedule, staged) == Sum([job \in Jobs |->
    IF job \in Scheduled(schedule)
    THEN (Cardinality(Jobs) + 1) ^ Rank(job, staged) ELSE 0], Jobs)
Utility(schedule) == Score(schedule, TRUE)
Preferred == Max({Utility(schedule) : schedule \in ConservingSchedules})
IntentSchedules == {schedule \in ConservingSchedules :
    Utility(schedule) = Preferred}
(* Known bug "ignore-stage": the utility of priority alone.               *)
PriorityOnly == Max({Score(schedule, FALSE) :
    schedule \in ConservingSchedules})
(* Mutation models withholding a lower-rank job even when every pool has  *)
(* enough capacity. It must fail P1, not be excused by a wait envelope.     *)
PolicySchedules == IF Policy = "withhold-lower" THEN
    {schedule \in FeasibleSchedules :
        \A job \in Scheduled(schedule) : Priority[job] = 1}
    ELSE IF Policy = "ignore-priority" THEN ConservingSchedules
    ELSE IF Policy = "ignore-stage" THEN {schedule \in ConservingSchedules :
        Score(schedule, FALSE) = PriorityOnly}
    ELSE IntentSchedules

Init ==
    /\ now = 0
    /\ starts = [job \in Jobs |-> -1]
    /\ routes = [job \in Jobs |-> CHOOSE pool \in Pools : TRUE]
    /\ dispatchedPriority = [job \in Jobs |-> 0]
    /\ plan \in PolicySchedules
Launch(job) ==
    /\ now < Horizon /\ starts[job] = -1 /\ plan[job].at = now
    /\ starts' = [starts EXCEPT ![job] = now]
    /\ routes' = [routes EXCEPT ![job] = plan[job].pool]
    /\ dispatchedPriority' = [dispatchedPriority EXCEPT
        ![job] = DispatchPriority(job)]
    /\ UNCHANGED <<now, plan>>
Tick ==
    /\ now < Horizon
    /\ \A job \in Jobs : plan[job].at = now => starts[job] >= 0
    /\ now' = now + 1
    /\ UNCHANGED <<starts, routes, plan, dispatchedPriority>>
Next == Tick \/ \E job \in Jobs : Launch(job)
Spec == Init /\ [][Next]_vars /\ WF_vars(Next)
Actual == [job \in Jobs |-> [at |-> starts[job], pool |-> routes[job]]]
TypeOK ==
    /\ now \in 0..Horizon /\ starts \in [Jobs -> {-1} \cup Times]
    /\ routes \in [Jobs -> Pools] /\ plan \in Schedules
    /\ dispatchedPriority \in [Jobs -> 0..3]
PhysicalSafety == Feasible(Actual)
P1Conservation == now = Horizon => Actual \in ConservingSchedules
P2ScarcityOrder == now = Horizon => Utility(Actual) = Preferred
PriorityInherited == [] [\A job \in Jobs :
    (starts[job] = -1 /\ starts'[job] >= 0) =>
        dispatchedPriority'[job] = InheritedPriority(job)]_vars
TimeProgress == <> (now = Horizon)
==========================================================================
