\* SPDX-License-Identifier: MIT
----------------------- MODULE admission_placement -----------------------
(* Horizon-level admission specification. See README-admission-placement.  *)
(* Units are integer cost quanta and service slots, not production hours.   *)
EXTENDS Naturals, Integers, FiniteSets, TLC

CONSTANTS Jobs, Pools, Horizon, Eligible, Arrival, Class, Depends, Exempt,
          Cost, InitialUsed, Ceiling, Period, Slots, Budget, Burn,
          RequiredBy, Quantum, Policy

VARIABLES now, starts, routes, dispatchedClass, plans
vars == <<now, starts, routes, dispatchedClass, plans>>

RECURSIVE Total(_, _)
Total(f, domain) ==
    IF domain = {} THEN 0
    ELSE LET j == CHOOSE j \in domain : TRUE
         IN f[j] + Total(f, domain \ {j})

Min(s) == CHOOSE n \in s : \A m \in s : n <= m
Max(s) == CHOOSE n \in s : \A m \in s : n >= m
Times == 0..(Horizon - 1)
Epoch(p, t) == t \div Period[p]
Done == {j \in Jobs : starts[j] >= 0}

(* A dependency inherits through the entire finite dependency graph.       *)
RECURSIVE Blockers(_, _)
Blockers(j, seen) ==
    IF j \in seen THEN {}
    ELSE {j} \cup UNION {Blockers(k, seen \cup {j}) : k \in Depends[j]}
EffectiveClass(j) ==
    Min({Class[k] : k \in {k \in Jobs : j \in Blockers(k, {})}})

Used(s, r, p, t) ==
    (IF Epoch(p, t) = 0 THEN InitialUsed[p] ELSE 0)
    + Total([j \in Jobs |-> Cost[j][p]],
            {j \in Jobs : /\ s[j] >= 0 /\ r[j] = p
                          /\ Epoch(p, s[j]) = Epoch(p, t)})
Count(s, r, p, t) ==
    Cardinality({j \in Jobs : s[j] = t /\ r[j] = p})
Ready(j) == /\ j \notin Done
            /\ Arrival[j] <= now
            /\ \A k \in Depends[j] : starts[k] >= 0 /\ starts[k] < now
Observed(p) == (Used(starts, routes, p, now) \div Quantum[p]) * Quantum[p]
Share(c) == CASE c = 1 -> 100 [] c = 2 -> 75 [] OTHER -> 50

(* Current admission checks the observed ceiling, not a reservation for    *)
(* the next job. Exempt burn is in Burn, but its jobs bypass that check.    *)
BudgetAllows(j, p) ==
    \/ j \in Exempt
    \/ (Burn[p] + Cost[j][p]) * 100 <= Budget[p] * Share(Class[j])
CanLaunch(j, p) ==
    /\ now < Horizon
    /\ Ready(j)
    /\ p \in Eligible[j]
    /\ Count(starts, routes, p, now) < Slots[p][now]
    /\ Observed(p) < Ceiling[p]
    /\ IF Policy = "current" THEN BudgetAllows(j, p) ELSE TRUE

ReserveAllows(j, p) ==
    /\ now < Horizon
    /\ Ready(j)
    /\ now < RequiredBy[j]
    /\ p \in Eligible[j]
    /\ Count(starts, routes, p, now) < Slots[p][now]
    /\ Used(starts, routes, p, now) + Cost[j][p] <= Ceiling[p]
EffectiveExempt(j) == \E k \in Exempt : j \in Blockers(k, {})
Higher(k, j) ==
    \/ EffectiveClass(k) < EffectiveClass(j)
    \/ /\ EffectiveClass(k) = EffectiveClass(j)
       /\ EffectiveExempt(k) /\ ~EffectiveExempt(j)
PriorityAllows(j) ==
    ~\E k \in Jobs, p \in Pools : Higher(k, j) /\ ReserveAllows(k, p)
Expiry(p, t) == (Epoch(p, t) + 1) * Period[p]

(* All physical schedules, including deferral and future arrivals. This    *)
(* is a bounded specification oracle, NOT a proposed production solver.   *)
Schedules == [Jobs -> [at : {-1} \cup Times, pool : Pools]]
Scheduled(s) == {j \in Jobs : s[j].at >= 0}
ScheduleStarts(s) == [j \in Jobs |-> s[j].at]
ScheduleRoutes(s) == [j \in Jobs |-> s[j].pool]
Feasible(s) ==
    /\ \A j \in Scheduled(s) :
        /\ s[j].pool \in Eligible[j]
        /\ Arrival[j] <= s[j].at
        /\ s[j].at < RequiredBy[j]
        /\ \A k \in Depends[j] :
            /\ k \in Scheduled(s)
            /\ s[k].at < s[j].at
    /\ \A p \in Pools, t \in Times :
        /\ Used(ScheduleStarts(s), ScheduleRoutes(s), p, t) <= Ceiling[p]
        /\ Count(ScheduleStarts(s), ScheduleRoutes(s), p, t) <= Slots[p][t]
FeasibleSchedules == {s \in Schedules : Feasible(s)}
ReadyAt(s, j, t) ==
    /\ Arrival[j] <= t /\ t < RequiredBy[j]
    /\ s[j].at = -1 \/ s[j].at >= t
    /\ \A k \in Depends[j] : s[k].at >= 0 /\ s[k].at < t
BeforePriority(s, j, t) == [k \in Jobs |->
    IF s[k].at < t \/ (s[k].at = t /\ Higher(k, j))
    THEN s[k].at ELSE -1]
FitsBefore(s, k, p, j, t) ==
    /\ Count(BeforePriority(s, j, t), ScheduleRoutes(s), p, t) < Slots[p][t]
    /\ Used(BeforePriority(s, j, t), ScheduleRoutes(s), p, t) + Cost[k][p]
        <= Ceiling[p]

(* Precedence is an admissibility constraint, not a throughput tiebreak.   *)
(* Same-slot higher-priority launches are charged before a lower launch.  *)
Precedence(s) == \A j \in Scheduled(s), k \in Jobs :
    LET t == s[j].at IN
    (Higher(k, j) /\ ReadyAt(s, k, t) /\ s[k].at # t) =>
        ~\E p \in Eligible[k] : FitsBefore(s, k, p, j, t)
AdmissibleSchedules == {s \in FeasibleSchedules : Precedence(s)}
PlannedPolicy ==
    Policy \in {"candidate", "no-surplus", "throughput", "idle-surplus"}
PolicySchedules == IF Policy = "throughput" \/ ~PlannedPolicy
    THEN FeasibleSchedules ELSE AdmissibleSchedules
BestCompleted == Max({Cardinality(Scheduled(s)) : s \in PolicySchedules})
DemandFeasible == BestCompleted = Cardinality(Jobs)

(* Candidate: preserve an optimal admissible extension of the committed    *)
(* prefix. Unlike cheapest-now, this may intentionally wait for local.     *)
(* This offline finite solver needs the fixture's future arrivals; it is   *)
(* a design reference, not an implementable online admission claim.        *)
CandidateAllows(j, p) ==
    /\ Ready(j)
    /\ \E s \in plans : s[j].at = now /\ s[j].pool = p
CandidateReady == {j \in Jobs : \E p \in Pools : CandidateAllows(j, p)}
CandidateFirst(j) ==
    /\ \A k \in CandidateReady : EffectiveClass(j) <= EffectiveClass(k)
    /\ EffectiveExempt(j) \/ ~\E k \in CandidateReady :
        EffectiveClass(k) = EffectiveClass(j) /\ EffectiveExempt(k)
Soonest(j, p) == \A q \in Pools : CandidateAllows(j, q) =>
    Expiry(p, now) <= Expiry(q, now)
ExpiringReady == \E j \in Jobs, p \in Pools :
    /\ CandidateAllows(j, p) /\ ReserveAllows(j, p) /\ PriorityAllows(j)
    /\ Expiry(p, now) = now + 1

Init == /\ now = 0
        /\ starts = [j \in Jobs |-> -1]
        /\ routes = [j \in Jobs |-> CHOOSE p \in Pools : TRUE]
        /\ dispatchedClass = [j \in Jobs |-> 0]
        /\ plans = IF PlannedPolicy THEN
            {s \in PolicySchedules : Cardinality(Scheduled(s)) = BestCompleted}
            ELSE {}

(* Pool cost order is fixture data: "local" precedes "quota". A busy     *)
(* local pool is unavailable NOW, although its later slots still perish.  *)
CheapestNow(j, p) ==
    p = "local" \/ ~CanLaunch(j, "local")
First(j) ==
    /\ \A k \in {k \in Jobs : Ready(k)} : Class[j] <= Class[k]
    /\ (j \in Exempt \/ ~\E k \in Exempt : Ready(k))

Launch(j, p) ==
    /\ IF PlannedPolicy THEN ReserveAllows(j, p) ELSE CanLaunch(j, p)
    /\ IF PlannedPolicy
       THEN /\ CandidateAllows(j, p)
            /\ IF Policy = "throughput" THEN CandidateFirst(j)
               ELSE PriorityAllows(j)
            /\ Policy \in {"throughput", "no-surplus"} \/ Soonest(j, p)
       ELSE First(j) /\ CheapestNow(j, p)
    /\ starts' = [starts EXCEPT ![j] = now]
    /\ routes' = [routes EXCEPT ![j] = p]
    /\ dispatchedClass' = [dispatchedClass EXCEPT ![j] =
        IF PlannedPolicy THEN EffectiveClass(j) ELSE Class[j]]
    /\ plans' = {s \in plans : s[j].at = now /\ s[j].pool = p}
    /\ UNCHANGED now

Tick ==
    /\ now < Horizon
    /\ Policy # "candidate" \/ ~ExpiringReady
    /\ IF PlannedPolicy
       THEN \E s \in plans : \A j \in Jobs \ Done : s[j].at # now
       ELSE ~\E j \in Jobs, p \in Pools :
           CanLaunch(j, p) /\ First(j) /\ CheapestNow(j, p)
    /\ now' = now + 1
    /\ plans' = {s \in plans : \A j \in Jobs \ Done : s[j].at # now}
    /\ UNCHANGED <<starts, routes, dispatchedClass>>
Next == Tick \/ \E j \in Jobs, p \in Pools : Launch(j, p)
Spec == Init /\ [][Next]_vars /\ WF_vars(Next)

TypeOK ==
    /\ now \in 0..Horizon
    /\ starts \in [Jobs -> {-1} \cup Times]
    /\ routes \in [Jobs -> Pools]
    /\ dispatchedClass \in [Jobs -> 0..3]
CeilingSafe == \A p \in Pools, t \in Times :
    Used(starts, routes, p, t) <= Ceiling[p]
Inheritance == \A j \in Done : dispatchedClass[j] = EffectiveClass(j)

(* Bound is supplied by the work's required completion, not a chosen      *)
(* aging constant. Admission must reserve time for its dependency chain.  *)
BoundedWait == DemandFeasible =>
    \A j \in Jobs : now >= RequiredBy[j] => j \in Done
EventuallyServed == DemandFeasible => (\A j \in Jobs : <> (j \in Done))
ClassPrecedence == [] [\A j \in Jobs :
    (starts[j] = -1 /\ starts'[j] = now) => PriorityAllows(j)]_vars
SurplusAware == [] [\A j \in Jobs :
    (starts[j] = -1 /\ starts'[j] = now) =>
        \A p \in Pools : CandidateAllows(j, p) =>
            Expiry(routes'[j], now) <= Expiry(p, now)]_vars
NoExpiringIdle == [] [(now' = now + 1) => ~ExpiringReady]_vars

(* "Unused eligible capacity" means avoidably unserved work under the     *)
(* same arrivals, eligibility, dependencies, slots and period ceilings.    *)
(* This avoids demanding that one job consume two pools simultaneously.   *)
NoAvoidableWaste == now = Horizon => Cardinality(Done) = BestCompleted

=============================================================================
