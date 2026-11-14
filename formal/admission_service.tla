\* SPDX-License-Identifier: MIT
------------------------ MODULE admission_service ------------------------
(* Online single-pool service extension of README-admission-placement.md. *)
(* Arrival is an environment input, never read ahead by dispatch.          *)
EXTENDS Naturals, Integers, FiniteSets, TLC

CONSTANTS Jobs, Class, Depends, Exempt, Arrival, Duration, Cost, Ceiling,
          Purpose, MaximumClass1Wait, MaximumClass2Wait, MaximumClass3Wait,
          MaximumWatcherWait, MaximumDispatchDelay, Horizon, Policy

VARIABLES now, starts, finishes, active, remaining, reserved, dispatchDelay
vars == <<now, starts, finishes, active, remaining, reserved, dispatchDelay>>

ASSUME /\ IsFiniteSet(Jobs)
       /\ Class \in [Jobs -> 1..3]
       /\ Depends \in [Jobs -> SUBSET Jobs]
       /\ Exempt \subseteq Jobs
       /\ Arrival \in [Jobs -> Nat]
       /\ Duration \in [Jobs -> Nat \ {0}]
       /\ Cost \in [Jobs -> Nat]
       /\ Ceiling \in Nat /\ Horizon \in Nat
       /\ MaximumClass1Wait \in Nat /\ MaximumClass2Wait \in Nat
       /\ MaximumClass3Wait \in Nat /\ MaximumWatcherWait \in Nat
       /\ MaximumDispatchDelay \in Nat

RECURSIVE Sum(_, _)
Sum(values, domain) == IF domain = {} THEN 0
    ELSE LET item == CHOOSE item \in domain : TRUE IN
        values[item] + Sum(values, domain \ {item})
RECURSIVE Ancestors(_, _)
Ancestors(job, seen) == IF job \in seen THEN {} ELSE
    {job} \cup UNION {Ancestors(dep, seen \cup {job}) : dep \in Depends[job]}
Min(values) == CHOOSE value \in values :
    \A other \in values : value <= other
MaximumWait(job) == CASE Purpose[job] = "watcher" -> MaximumWatcherWait
    [] Class[job] = 1 -> MaximumClass1Wait
    [] Class[job] = 2 -> MaximumClass2Wait
    [] OTHER -> MaximumClass3Wait
Queued == {job \in Jobs : Arrival[job] <= now /\ starts[job] = -1}
Completed == {job \in Jobs : finishes[job] >= 0}
Ready == {job \in Queued : Depends[job] \subseteq Completed}
EffectiveClass(job) == Min({Class[owner] : owner \in
    {owner \in Queued \cup active : job \in Ancestors(owner, {})} \cup {job}})
EffectiveExempt(job) == \E owner \in Exempt \cap (Queued \cup active) :
    job \in Ancestors(owner, {})
IntentHigher(other, job) ==
    \/ EffectiveClass(other) < EffectiveClass(job)
    \/ /\ EffectiveClass(other) = EffectiveClass(job)
       /\ EffectiveExempt(other) /\ ~EffectiveExempt(job)
DispatchClass(job) == IF Policy = "no-inheritance" THEN Class[job]
    ELSE EffectiveClass(job)
Higher(other, job) ==
    \/ DispatchClass(other) < DispatchClass(job)
    \/ /\ DispatchClass(other) = DispatchClass(job)
       /\ EffectiveExempt(other) /\ ~EffectiveExempt(job)
Reservable(job) == reserved + Cost[job] <= Ceiling
Eligible == {job \in Ready : Reservable(job)}
ServiceQuantum == IF Policy = "unbounded-service" THEN 0 ELSE 1

(* A sufficient burst envelope, not a claim about unconstrained traffic.  *)
(* Dependencies arrive no later than owners; all work fits this period.   *)
(* Each job's wait includes every other job's service and all dispatch     *)
(* gaps. These hypotheses mention inputs, not starts or policy decisions. *)
DemandEnvelope ==
    /\ Sum(Cost, Jobs) <= Ceiling
    /\ \A job \in Jobs :
        /\ job \notin UNION {Ancestors(dep, {}) : dep \in Depends[job]}
        /\ \A dep \in Depends[job] : Arrival[dep] <= Arrival[job]
        /\ Sum(Duration, Jobs \ {job})
            + Cardinality(Jobs) * MaximumDispatchDelay <= MaximumWait(job)

Init ==
    /\ now = 0
    /\ starts = [job \in Jobs |-> -1]
    /\ finishes = [job \in Jobs |-> -1]
    /\ active = {}
    /\ remaining = [job \in Jobs |-> Duration[job]]
    /\ reserved = 0
    /\ dispatchDelay = 0

Launch(job) ==
    /\ active = {}
    /\ job \in Eligible
    /\ \A other \in Eligible : ~Higher(other, job)
    /\ Policy # "fixed-burn"
    /\ starts' = [starts EXCEPT ![job] = now]
    /\ active' = {job}
    /\ reserved' = reserved +
        IF Policy = "uncharged-exempt" /\ job \in Exempt THEN 0 ELSE Cost[job]
    /\ dispatchDelay' = 0
    /\ UNCHANGED <<now, finishes, remaining>>

Tick ==
    /\ now < Horizon
    /\ active # {} \/ Eligible = {}
        \/ dispatchDelay < MaximumDispatchDelay \/ Policy = "fixed-burn"
    /\ now' = now + 1
    /\ remaining' = [job \in Jobs |->
        IF job \in active THEN remaining[job] - ServiceQuantum
        ELSE remaining[job]]
    /\ finishes' = [job \in Jobs |->
        IF job \in active /\ remaining[job] = ServiceQuantum THEN now + 1
        ELSE finishes[job]]
    /\ active' = {job \in active : remaining[job] > ServiceQuantum}
    /\ dispatchDelay' = IF active = {} /\ Eligible # {}
        THEN dispatchDelay + 1 ELSE 0
    /\ UNCHANGED <<starts, reserved>>

Next == Tick \/ \E job \in Jobs : Launch(job)
Spec == Init /\ [][Next]_vars /\ WF_vars(Next)

TypeOK ==
    /\ now \in 0..Horizon
    /\ starts \in [Jobs -> {-1} \cup 0..Horizon]
    /\ finishes \in [Jobs -> {-1} \cup 0..Horizon]
    /\ active \subseteq Jobs /\ Cardinality(active) <= 1
    /\ remaining \in [Jobs -> Nat]
    /\ reserved \in Nat /\ dispatchDelay \in Nat
CeilingSafe == Sum(Cost, {job \in Jobs : starts[job] >= 0}) <= Ceiling
SharedAccounting == reserved = Sum(Cost, {job \in Jobs : starts[job] >= 0})
DependenciesComplete == \A job \in Jobs : starts[job] >= 0 =>
    \A dep \in Depends[job] :
        finishes[dep] >= 0 /\ finishes[dep] <= starts[job]
BoundedWait == DemandEnvelope => \A job \in Jobs :
    now > Arrival[job] + MaximumWait(job) => starts[job] >= 0
ClassPrecedence == [] [\A job \in Jobs :
    (starts[job] = -1 /\ starts'[job] = now) =>
        \A other \in Eligible : ~IntentHigher(other, job)]_vars
HorizonReached == <> (now = Horizon)
==========================================================================
