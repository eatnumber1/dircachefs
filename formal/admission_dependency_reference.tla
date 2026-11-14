\* SPDX-License-Identifier: MIT
---------------- MODULE admission_dependency_reference ----------------
(* Main 385-387: bounded offline oracle for dependency-derived reserves. *)
(* All demand, windows, routes and measured coordination ratios are input. *)
(* It neither predicts unknown arrivals nor derives an empirical ratio. *)
EXTENDS admission_quota_reference
CONSTANTS WorkerJobs, CoordinatorPool, DependentPool, CoDrawnPools,
          CoordinatorPointsPerUnit, SupplyPolicy
(* One homogeneous worker-model profile per fixture: normalized unit spend *)
(* and one distinct prerequisite turn per worker unit. Shared prerequisite *)
(* amortization and competing worker profiles need a broader cost envelope. *)
ASSUME /\ WorkerJobs \subseteq Jobs
       /\ CoordinatorPool \in Pools /\ DependentPool \in Pools
       /\ CoDrawnPools \subseteq Pools \ {CoordinatorPool}
       /\ CoordinatorPointsPerUnit \in Nat \ {0}
       /\ \A job \in WorkerJobs :
           /\ Eligible[job] = {DependentPool}
           /\ Cost[job][DependentPool] = 1
           /\ Cardinality(Depends[job]) = 1
           /\ Depends[job] \subseteq Jobs \ WorkerJobs
           /\ \A prerequisite \in Depends[job] :
               Cost[prerequisite][CoordinatorPool] = CoordinatorPointsPerUnit
       /\ \A one, two \in WorkerJobs :
           /\ Priority[one] = Priority[two]
           /\ one # two => Depends[one] \cap Depends[two] = {}

JointDraws(job, route) == IF job \in WorkerJobs
    THEN {route} \cup CoDrawnPools ELSE {route}
JointSpent(schedule, pool, epoch) ==
    Sum([job \in Jobs |-> Cost[job][pool]],
        {job \in Scheduled(schedule) :
            /\ pool \in JointDraws(job, schedule[job].pool)
            /\ Epoch(pool, schedule[job].at) = epoch})
JointOccupants(schedule, pool, time) == {job \in Scheduled(schedule) :
    /\ pool \in JointDraws(job, schedule[job].pool)
    /\ schedule[job].at <= time
    /\ time < schedule[job].at + Duration[job]}

(* The independent supply oracle deliberately omits coordinator resources *)
(* and prerequisites: it measures the worker supply that needs funding.   *)
(* Otherwise an exhausted coordinator pool would hide stranded supply.   *)
SupplyPlans(joint) == {schedule \in Schedules :
    /\ Scheduled(schedule) \subseteq WorkerJobs
    /\ \A job \in Scheduled(schedule) :
        /\ Arrival[job] <= schedule[job].at
        /\ schedule[job].pool \in Eligible[job]
    /\ \A job \in WorkerJobs :
        IF starts[job] >= 0 THEN
            /\ schedule[job].at = starts[job]
            /\ schedule[job].pool = routes[job]
        ELSE schedule[job].at = -1 \/ schedule[job].at >= now
    /\ \A key \in WindowKeys :
        (joint \/ key[1] = DependentPool) =>
            JointSpent(schedule, key[1], key[2]) <= Ceiling[key[1]]
    /\ \A pool \in Pools, time \in Times :
        Cardinality(JointOccupants(schedule, pool, time)) <= Slots[pool]}
PoolEnd(pool) == IF WindowLength[pool] = 0 THEN now + 1
    ELSE (Epoch(pool, now) + 1) * WindowLength[pool]
PendingWorkers(schedule, ending) == {job \in WorkerJobs :
    /\ starts[job] = -1
    /\ now <= schedule[job].at /\ schedule[job].at < ending}
Supply(schedule, ending) == Sum(
    [job \in Jobs |-> Cost[job][DependentPool]],
    PendingWorkers(schedule, ending))
Unfunded(schedule, ending) == Sum(
    [job \in Jobs |-> Cost[job][DependentPool]],
    {job \in PendingWorkers(schedule, ending) :
        \E prerequisite \in Depends[job] : starts[prerequisite] = -1})
JointSupply == Max({Supply(schedule, PoolEnd(CoordinatorPool)) :
    schedule \in SupplyPlans(TRUE)})
(* Already-funded work can spend the same co-drawn supply. Among plans   *)
(* spending all reachable supply, reserve only the additional funding    *)
(* needed, not funding for an interchangeable, unchosen worker as well.  *)
UnfundedUnits(joint) ==
    LET plans == SupplyPlans(joint)
        ending == PoolEnd(CoordinatorPool)
        supply == Max({Supply(schedule, ending) : schedule \in plans})
    IN Min({Unfunded(schedule, ending) : schedule \in
        {candidate \in plans : Supply(candidate, ending) = supply}})
JointUnfunded == UnfundedUnits(TRUE)
ReachableWorker(job) == \E schedule \in SupplyPlans(TRUE) :
    job \in PendingWorkers(schedule, PoolEnd(CoordinatorPool))
DependencyPriority(job) == Min({Priority[owner] : owner \in
    {candidate \in Jobs :
        /\ starts[candidate] = -1 /\ job \in Closure(candidate, {})
        /\ (candidate \notin WorkerJobs \/ ReachableWorker(candidate))}}
    \cup {Priority[job]})
(* PriorityInherited's derivation of DependencyPriority: up from the job, *)
(* past the workers no supply plan reaches.                               *)
ReachableInheritedPriority(job) == Min({Priority[owner] : owner \in
    {owner \in Upstream(job, {}) :
        /\ starts[owner] = -1
        /\ (owner \notin WorkerJobs \/ ReachableWorker(owner))}}
    \cup {Priority[job]})
SelectedSupplyPlans == SupplyPlans(SupplyPolicy # "short-only")
(* Known bug "single-slot": supply is left unknown, so nothing is reserved, *)
(* unless the worker route has one slot; Main 397 rules k-slot and metered *)
(* leaves live kinds whose supply is known.                                *)
SupplyKnown == SupplyPolicy # "single-slot" \/
    Min({Slots[pool] : pool \in {DependentPool} \cup CoDrawnPools}) = 1
ReservedCoordinatorPoints == IF SupplyKnown
    THEN CoordinatorPointsPerUnit * UnfundedUnits(SupplyPolicy # "short-only")
    ELSE 0
(* Main 397, production's closed form (admission_dependencies.joint_supply) *)
(* at time 0, nothing used or held (production also subtracts those; F960) *)
(* for queued homogeneous workers: the fewest of the demand, the slots      *)
(* times the starts each fits before the coordinator pool's end, and each  *)
(* drawn pool's ceiling over the windows that open before it, over the     *)
(* unit cost. A zero window retains no budget: it bounds nothing unless    *)
(* one unit's cost exceeds its ceiling. Arrivals are not in it, so a       *)
(* fixture asserts it only where they do not bind.                         *)
ClosedFormSupply ==
    LET ending == PoolEnd(CoordinatorPool)
        unit == CHOOSE job \in WorkerJobs : TRUE
        drawn == {DependentPool} \cup CoDrawnPools
        demand == Cardinality(WorkerJobs)
        starts_per_slot == (ending - now + Duration[unit] - 1) \div Duration[unit]
        slots == Min({Slots[pool] : pool \in drawn}) * starts_per_slot
        windows(pool) == ((ending - 1) \div WindowLength[pool])
            - (now \div WindowLength[pool]) + 1
        quota(pool) ==
            IF Cost[unit][pool] = 0 THEN demand
            ELSE IF WindowLength[pool] = 0 THEN
                IF Cost[unit][pool] > Ceiling[pool] THEN 0 ELSE demand
            ELSE (windows(pool) * Ceiling[pool]) \div Cost[unit][pool]
    IN Min({demand, slots} \cup {quota(pool) : pool \in drawn})
CurrentClaimPoints == Max({Supply(schedule, PoolEnd(DependentPool)) :
    schedule \in SelectedSupplyPlans})
(* A zero-window opportunity cannot donate an expiry claim across ticks. *)
(* Its future service opportunities can still require advance funding.  *)
DependencyClaims == IF CurrentClaimPoints = 0 \/ WindowLength[DependentPool] = 0
    THEN {} ELSE
    {[pool |-> DependentPool, points |-> CurrentClaimPoints,
      expires_at |-> PoolEnd(DependentPool),
      priority |-> Min({Priority[job] : job \in WorkerJobs})]}

(* Co-drawn pools bound one joint supply plan, not separate reservations  *)
(* for each visible meter. Different windows retain independent epochs.  *)
JointPhysicalSafety == \A key \in WindowKeys :
    JointSpent(Actual, key[1], key[2]) <= Ceiling[key[1]]
ReservationMatchesJointSupply ==
    ReservedCoordinatorPoints = CoordinatorPointsPerUnit * JointUnfunded
NoUnreachableClaim == JointSupply = 0 =>
    /\ ReservedCoordinatorPoints = 0 /\ DependencyClaims = {}
NoUnreachableInheritance == JointSupply = 0 =>
    \A job \in Jobs \ WorkerJobs : EffectivePriority(job) = Priority[job]
ReservationFits ==
    Spent(Actual, CoordinatorPool, Epoch(CoordinatorPool, now)) +
        ReservedCoordinatorPoints <= Ceiling[CoordinatorPool]
StrandedSupply == IF ReservedCoordinatorPoints >
    Ceiling[CoordinatorPool] - Spent(Actual, CoordinatorPool,
                                    Epoch(CoordinatorPool, now))
    THEN JointSupply ELSE 0
DependencyBreaches == IF StrandedSupply = 0 THEN {} ELSE
    {[kind |-> "stranded quota", coordinator_pool |-> CoordinatorPool,
      dependent_pool |-> DependentPool, points |-> StrandedSupply,
      expires_at |-> PoolEnd(CoordinatorPool)]}
StrandingIsReported == StrandedSupply > 0 =>
    \E breach \in DependencyBreaches :
        /\ breach.coordinator_pool = CoordinatorPool
        /\ breach.dependent_pool = DependentPool
        /\ breach.points = JointSupply
NoFalseStranding == JointSupply = 0 => DependencyBreaches = {}
NoReserveAfterHorizon == now = Horizon => ReservedCoordinatorPoints = 0
=======================================================================
