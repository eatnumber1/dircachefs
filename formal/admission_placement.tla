\* SPDX-License-Identifier: MIT
----------------------- MODULE admission_placement -----------------------
(* Horizon-level admission specification. See README-admission-placement.  *)
(* Units are integer cost quanta and service slots, not production hours.   *)
EXTENDS Naturals, Integers, FiniteSets, TLC

CONSTANTS Jobs, Pools, Horizon, Eligible, Arrival, Class, Depends, Exempt,
          Cost, InitialUsed, Ceiling, Period, Slots, Budget, Burn,
          RequiredBy, Quantum, Policy

VARIABLES now, starts, routes, dispatchedClass, plans, ideal,
          bestPlan, bestIntent
vars == <<now, starts, routes, dispatchedClass, plans, ideal,
          bestPlan, bestIntent>>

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
(* Percent-scaled tools/agents/priority_class.py:SHARES (line 38), used by *)
(* tools/agents/admission.py:budget_refusal (lines 406-414).               *)
Share(c) == CASE c = 1 -> 100 [] c = 2 -> 75 [] OTHER -> 50

(* Current admission checks the observed ceiling, not a reservation for    *)
(* the next job. Exempt burn is in Burn, but its jobs bypass that check.    *)
(* budget_refusal:414 compares burn + cost with share * budget. This       *)
(* integer abstraction omits its epsilon; Burn/Cost/Budget are fixtures.   *)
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
    /\ Policy = "no-deadline" \/ now < RequiredBy[j]
    /\ p \in Eligible[j]
    /\ Count(starts, routes, p, now) < Slots[p][now]
    /\ Used(starts, routes, p, now) + Cost[j][p] <= Ceiling[p]
EffectiveExempt(j) == \E k \in Exempt : j \in Blockers(k, {})
IntentHigher(k, j) ==
    \/ EffectiveClass(k) < EffectiveClass(j)
    \/ /\ EffectiveClass(k) = EffectiveClass(j)
       /\ EffectiveExempt(k) /\ ~EffectiveExempt(j)
IntentOrder == [k \in Jobs |-> [j \in Jobs |-> IntentHigher(k, j)]]
DispatchClass(j) == IF Policy = "no-inheritance" THEN Class[j]
    ELSE EffectiveClass(j)
Higher(k, j) ==
    \/ DispatchClass(k) < DispatchClass(j)
    \/ /\ DispatchClass(k) = DispatchClass(j)
       /\ Policy # "no-exempt"
       /\ EffectiveExempt(k) /\ ~EffectiveExempt(j)
DispatchOrder == [k \in Jobs |-> [j \in Jobs |-> Higher(k, j)]]
PriorityAllows(j) ==
    ~\E k \in Jobs, p \in Pools : Higher(k, j) /\ ReserveAllows(k, p)
Expiry(p, t) == (Epoch(p, t) + 1) * Period[p]

(* All physical schedules, including deferral and future arrivals. This    *)
(* is a bounded specification oracle, NOT a proposed production solver.   *)
Schedules == [Jobs -> [at : {-1} \cup Times, pool : Pools]]
Scheduled(s) == {j \in Jobs : s[j].at >= 0}
ScheduleStarts(s) == [j \in Jobs |-> s[j].at]
ScheduleRoutes(s) == [j \in Jobs |-> s[j].pool]
FeasibleWithBounds(s, bounds) ==
    /\ \A j \in Scheduled(s) :
        /\ s[j].pool \in Eligible[j]
        /\ Arrival[j] <= s[j].at
        /\ ~bounds \/ s[j].at < RequiredBy[j]
        /\ \A k \in Depends[j] :
            /\ k \in Scheduled(s)
            /\ s[k].at < s[j].at
    /\ \A p \in Pools, t \in Times :
        /\ Used(ScheduleStarts(s), ScheduleRoutes(s), p, t) <= Ceiling[p]
        /\ Count(ScheduleStarts(s), ScheduleRoutes(s), p, t) <= Slots[p][t]
Feasible(s) == FeasibleWithBounds(s, TRUE)
FeasibleSchedules == {s \in Schedules : Feasible(s)}
ReadyAt(s, j, t) ==
    /\ Arrival[j] <= t /\ t < RequiredBy[j]
    /\ s[j].at = -1 \/ s[j].at >= t
    /\ \A k \in Depends[j] : s[k].at >= 0 /\ s[k].at < t
BeforePriority(s, j, t, order) == [k \in Jobs |->
    IF s[k].at < t \/ (s[k].at = t /\ order[k][j])
    THEN s[k].at ELSE -1]
FitsBefore(s, k, p, j, t, order) ==
    /\ Count(BeforePriority(s, j, t, order), ScheduleRoutes(s), p, t)
        < Slots[p][t]
    /\ Used(BeforePriority(s, j, t, order), ScheduleRoutes(s), p, t) + Cost[k][p]
        <= Ceiling[p]

(* Precedence is an admissibility constraint, not a throughput tiebreak.   *)
(* Same-slot higher-priority launches are charged before a lower launch.  *)
PrecedenceUsing(s, order) == \A j \in Scheduled(s), k \in Jobs :
    LET t == s[j].at IN
    (order[k][j] /\ ReadyAt(s, k, t) /\ s[k].at # t) =>
        ~\E p \in Eligible[k] : FitsBefore(s, k, p, j, t, order)
AdmissibleSchedules == {s \in FeasibleSchedules :
    PrecedenceUsing(s, IntentOrder)}

(* Base exceeds all job counts: these digits order class 1 before 2        *)
(* before 3, and exempt before ordinary within each class. Future arrivals *)
(* participate, so spending today cannot hide a class-1 refusal tomorrow.  *)
(* Raw Class scores requested completions; inherited rank orders service, *)
(* not extra class-1 rewards for each blocker. EffectiveExempt propagates  *)
(* the exempt tie preference to its blockers within their raw class.      *)
Utility(s) == Total([j \in Jobs |-> IF j \in Scheduled(s) THEN
    (Cardinality(Jobs) + 1) ^ ((3 - Class[j]) * 2
        + IF EffectiveExempt(j) THEN 1 ELSE 0) ELSE 0], Jobs)
ReferenceBest == Max({Utility(s) : s \in AdmissibleSchedules})
ReferenceOptimal(score) == {s \in AdmissibleSchedules : Utility(s) = score}
PlannedPolicy ==
    Policy \in {"candidate", "no-surplus", "throughput", "idle-surplus",
                "no-inheritance", "no-exempt", "no-deadline"}
PolicySchedules == {s \in Schedules :
    /\ FeasibleWithBounds(s, Policy # "no-deadline")
    /\ PrecedenceUsing(s, DispatchOrder)}
PlanScore(s) == IF Policy = "throughput" THEN Cardinality(Scheduled(s))
    ELSE Utility(s)
PlanBest == Max({PlanScore(s) : s \in PolicySchedules})
BestCompleted == Max({Cardinality(Scheduled(s)) : s \in FeasibleSchedules})
DemandFeasible == \E s \in (IF PlannedPolicy THEN ideal
    ELSE FeasibleSchedules) : Scheduled(s) = Jobs

(* Candidate: preserve an optimal admissible extension of the committed    *)
(* prefix. Unlike cheapest-now, this may intentionally wait for local.     *)
(* This offline finite solver needs the fixture's future arrivals; it is   *)
(* a design reference, not an implementable online admission claim.        *)
CandidateAllows(j, p) ==
    /\ Ready(j)
    /\ \E s \in plans : s[j].at = now /\ s[j].pool = p
Soonest(j, p) == \A q \in Pools : CandidateAllows(j, q) =>
    Expiry(p, now) <= Expiry(q, now)
ExpiringReady == \E j \in Jobs, p \in Pools :
    /\ CandidateAllows(j, p) /\ ReserveAllows(j, p) /\ PriorityAllows(j)
    /\ Expiry(p, now) = now + 1

Init == /\ now = 0
        /\ starts = [j \in Jobs |-> -1]
        /\ routes = [j \in Jobs |-> CHOOSE p \in Pools : TRUE]
        /\ dispatchedClass = [j \in Jobs |-> 0]
        /\ bestPlan = IF PlannedPolicy THEN PlanBest ELSE 0
        /\ bestIntent = IF PlannedPolicy THEN ReferenceBest ELSE 0
        /\ plans = IF PlannedPolicy THEN
            {s \in PolicySchedules : PlanScore(s) = bestPlan}
            ELSE {}
        /\ ideal = IF PlannedPolicy THEN
            ReferenceOptimal(bestIntent) ELSE {}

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
            /\ PriorityAllows(j)
            /\ Policy = "no-surplus" \/ Soonest(j, p)
       ELSE First(j) /\ CheapestNow(j, p)
    /\ starts' = [starts EXCEPT ![j] = now]
    /\ routes' = [routes EXCEPT ![j] = p]
    /\ dispatchedClass' = [dispatchedClass EXCEPT ![j] =
        IF PlannedPolicy THEN EffectiveClass(j) ELSE Class[j]]
    /\ plans' = {s \in plans : s[j].at = now /\ s[j].pool = p}
    /\ UNCHANGED <<now, ideal, bestPlan, bestIntent>>

Tick ==
    /\ now < Horizon
    /\ ~PlannedPolicy \/ Policy = "idle-surplus" \/ ~ExpiringReady
    /\ IF PlannedPolicy
       THEN \E s \in plans : \A j \in Jobs \ Done : s[j].at # now
       ELSE ~\E j \in Jobs, p \in Pools :
           CanLaunch(j, p) /\ First(j) /\ CheapestNow(j, p)
    /\ now' = now + 1
    /\ plans' = {s \in plans : \A j \in Jobs \ Done : s[j].at # now}
    /\ UNCHANGED <<starts, routes, dispatchedClass, ideal, bestPlan, bestIntent>>
Next == Tick \/ \E j \in Jobs, p \in Pools : Launch(j, p)
Spec == Init /\ [][Next]_vars /\ WF_vars(Next)

TypeOK ==
    /\ now \in 0..Horizon
    /\ starts \in [Jobs -> {-1} \cup Times]
    /\ routes \in [Jobs -> Pools]
    /\ dispatchedClass \in [Jobs -> 0..3]
    /\ bestPlan \in Nat /\ bestIntent \in Nat
CeilingSafe == \A p \in Pools, t \in Times :
    Used(starts, routes, p, t) <= Ceiling[p]
Inheritance == \A j \in Done : dispatchedClass[j] = EffectiveClass(j)

(* Bound is supplied by the work's required completion, not a chosen      *)
(* aging constant. Admission must reserve time for its dependency chain.  *)
BoundedWait == DemandFeasible =>
    \A j \in Jobs : now >= RequiredBy[j] => j \in Done
EventuallyServed == DemandFeasible => (\A j \in Jobs : <> (j \in Done))
ClassPrecedence == [] [\A j \in Jobs :
    (starts[j] = -1 /\ starts'[j] = now) =>
        ~\E k \in Jobs, p \in Pools :
            IntentOrder[k][j] /\ ReserveAllows(k, p)]_vars
SurplusAware == [] [\A j \in Jobs :
    (starts[j] = -1 /\ starts'[j] = now) =>
        \A p \in Pools : CandidateAllows(j, p) =>
            Expiry(routes'[j], now) <= Expiry(p, now)]_vars
NoExpiringIdle == [] [(now' = now + 1) => ~ExpiringReady]_vars

(* Reconstruct the committed schedule rather than inspect dispatch guards. *)
(* The candidate preserves this membership by construction; mutations      *)
(* exercise whether actual outcomes still match the fixed intent.          *)
ActualSchedule == [j \in Jobs |-> [at |-> starts[j], pool |-> routes[j]]]
HorizonOptimal == now = Horizon => ActualSchedule \in ideal
RequiredJobs == {j \in Jobs : \A s \in ideal : j \in Scheduled(s)}
RequiredJobBounds == \A j \in RequiredJobs :
    now >= RequiredBy[j] => j \in Done /\ starts[j] < RequiredBy[j]
NoAvoidableWaste == now = Horizon =>
    IF PlannedPolicy THEN ActualSchedule \in ideal
    ELSE Cardinality(Done) = BestCompleted

=============================================================================
