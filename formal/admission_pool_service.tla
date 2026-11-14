\* SPDX-License-Identifier: MIT
--------------------- MODULE admission_pool_service ---------------------
(* First cross-pool service litmus: all opportunities are known at zero. *)
(* A claim identifies the job spending a pool's quota and its prerequisite *)
(* closure. Not an unrestricted-arrival or global optimality theorem.     *)
EXTENDS Naturals, Integers, FiniteSets, TLC
CONSTANTS Jobs, Pools, EligiblePools, Class, Depends, Cost, Duration,
          WindowLength, Ceiling, Slots, ClaimJob, Horizon, Policy
VARIABLES now, starts, routes, finishes, active, spent, missed
vars == <<now, starts, routes, finishes, active, spent, missed>>

ASSUME /\ IsFiniteSet(Jobs) /\ IsFiniteSet(Pools) /\ Pools # {}
       /\ EligiblePools \in [Jobs -> SUBSET Pools]
       /\ Class \in [Jobs -> 1..3]
       /\ Depends \in [Jobs -> SUBSET Jobs]
       /\ Cost \in [Jobs -> [Pools -> Nat]]
       /\ Duration \in [Jobs -> Nat \ {0}]
       /\ WindowLength \in [Pools -> Nat]
       /\ Ceiling \in [Pools -> Nat] /\ Slots \in [Pools -> Nat]
       /\ ClaimJob \in [Pools -> Jobs] /\ Horizon \in Nat

RECURSIVE Closure(_, _)
Closure(job, seen) == IF job \in seen THEN {} ELSE {job} \cup
    UNION {Closure(dep, seen \cup {job}) : dep \in Depends[job]}
Min(values) == CHOOSE value \in values :
    \A other \in values : value <= other
RECURSIVE Sum(_, _)
Sum(values, domain) == IF domain = {} THEN 0 ELSE
    LET job == CHOOSE job \in domain : TRUE IN
        values[job] + Sum(values, domain \ {job})
(* A deliberately sufficient serial envelope for this first-window      *)
(* litmus. It includes the work on every prerequisite pool. Zero windows *)
(* require a ready job at the current instant; no positive service can   *)
(* be hidden inside that instant. Later replenishments are not modeled. *)
ClaimFeasible(pool) ==
    LET owner == ClaimJob[pool]
        needed == Closure(owner, {})
    IN /\ pool \in EligiblePools[owner]
       /\ \A job \in needed :
            job \notin UNION {Closure(dep, {}) : dep \in Depends[job]}
       /\ \E assignment \in [needed -> Pools] :
            /\ assignment[owner] = pool
            /\ \A job \in needed :
                /\ assignment[job] \in EligiblePools[job]
                /\ Slots[assignment[job]] > 0
                /\ LET ahead == Sum(Duration, needed \ {job}) IN
                   IF WindowLength[assignment[job]] = 0
                   THEN ahead = 0
                   ELSE ahead < WindowLength[assignment[job]]
            /\ \A source \in Pools :
                Sum([job \in needed |-> Cost[job][source]],
                    {job \in needed : assignment[job] = source})
                    <= Ceiling[source]
       /\ IF WindowLength[pool] = 0 THEN Depends[owner] = {}
          ELSE Sum(Duration, needed \ {owner}) < WindowLength[pool]

Pending == {job \in Jobs : starts[job] = -1}
Completed == {job \in Jobs : finishes[job] >= 0}
Ready == {job \in Pending : Depends[job] \subseteq Completed}
EffectiveClass(job) == Min({Class[owner] : owner \in
    {owner \in Pending : job \in Closure(owner, {})}} \cup {Class[job]})
ClaimPools(job) == {pool \in Pools :
    /\ ClaimFeasible(pool) /\ ClaimJob[pool] \in Pending
    /\ job \in Closure(ClaimJob[pool], {})}
ClaimExpiry(job) == Min({WindowLength[pool] : pool \in ClaimPools(job)}
    \cup {Horizon + 1})
Open(pool) == IF WindowLength[pool] = 0 THEN now = 0
    ELSE now < WindowLength[pool]
Fits(job, pool) ==
    /\ job \in Ready /\ pool \in EligiblePools[job] /\ Open(pool)
    /\ spent[pool] + Cost[job][pool] <= Ceiling[pool]
    /\ Cardinality({other \in active : routes[other] = pool}) < Slots[pool]
Candidates == {job \in Ready : \E pool \in Pools : Fits(job, pool)}
Higher(other, job) ==
    \/ EffectiveClass(other) < EffectiveClass(job)
    \/ /\ Policy = "claims" /\ EffectiveClass(other) = EffectiveClass(job)
       /\ ClaimExpiry(other) < ClaimExpiry(job)

Init ==
    /\ now = 0
    /\ starts = [job \in Jobs |-> -1]
    /\ routes = [job \in Jobs |-> CHOOSE pool \in Pools : TRUE]
    /\ finishes = [job \in Jobs |-> -1]
    /\ active = {} /\ spent = [pool \in Pools |-> 0] /\ missed = {}
Launch(job, pool) ==
    /\ Fits(job, pool)
    /\ \A other \in Candidates : ~Higher(other, job)
    /\ starts' = [starts EXCEPT ![job] = now]
    /\ routes' = [routes EXCEPT ![job] = pool]
    /\ active' = active \cup {job}
    /\ spent' = [spent EXCEPT ![pool] = @ + Cost[job][pool]]
    /\ UNCHANGED <<now, finishes, missed>>
Tick ==
    /\ now < Horizon
    /\ Candidates = {}
    /\ now' = now + 1
    /\ finishes' = [job \in Jobs |->
        IF job \in active /\ starts[job] + Duration[job] = now + 1
        THEN now + 1 ELSE finishes[job]]
    /\ active' = {job \in active :
        starts[job] + Duration[job] > now + 1}
    /\ missed' = missed \cup {pool \in Pools :
        /\ ClaimFeasible(pool) /\ ClaimJob[pool] \in Pending
        /\ WindowLength[pool] <= now + 1}
    /\ UNCHANGED <<starts, routes, spent>>
Next == Tick \/ \E job \in Jobs, pool \in Pools : Launch(job, pool)
Spec == Init /\ [][Next]_vars /\ WF_vars(Next)
TypeOK ==
    /\ now \in 0..Horizon
    /\ starts \in [Jobs -> {-1} \cup 0..Horizon]
    /\ routes \in [Jobs -> Pools]
    /\ finishes \in [Jobs -> {-1} \cup 0..Horizon]
    /\ active \subseteq Jobs /\ spent \in [Pools -> Nat]
    /\ missed \subseteq Pools
CeilingSafe == \A pool \in Pools : spent[pool] <= Ceiling[pool]
SlotsSafe == \A pool \in Pools :
    Cardinality({job \in active : routes[job] = pool}) <= Slots[pool]
DependenciesComplete == \A job \in Jobs : starts[job] >= 0 =>
    \A dep \in Depends[job] :
        finishes[dep] >= 0 /\ finishes[dep] <= starts[job]
DependencyConservation == missed = {}
SharedAccounting == \A pool \in Pools : spent[pool] =
    Sum([job \in Jobs |-> Cost[job][pool]],
        {job \in Jobs : starts[job] >= 0 /\ routes[job] = pool})
TimeProgress == <> (now = Horizon)
==========================================================================
