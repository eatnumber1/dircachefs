\* SPDX-License-Identifier: MIT
----------------------- MODULE admission_pick_loss -----------------------
(* F965 (Main 431-433): the online pick, judged by the P1 reference. The  *)
(* pick prices a pool by its loss: zero for a free pool (Price 0) and for *)
(* surplus, room beyond all the pending demand eligible for the pool;     *)
(* otherwise the pool's price. Among the pools admission would admit now  *)
(* (Candidates), the pick takes: (1) the least loss; (2) a pool with a    *)
(* free slot and zero loss before queueing behind a busy one; (3) the     *)
(* window that ends first (EDF). Step (4), the shortest measured service  *)
(* time, and (5), a stable order, have no input here: the model leaves    *)
(* their ties to every choice, so each order is checked. Steps (3) and    *)
(* (4) are separate steps, so russ may swap them (Main 432). Chain order  *)
(* is no step (Main 433).                                                 *)
(* PickPolicy "expected-cost" is production before F965: the pool of      *)
(* least expected cost, then wait for its slot. "ignore-busy" drops step  *)
(* (2) and "ignore-expiry" step (3); each fails P1 on its fixture.        *)
EXTENDS admission_quota_reference
CONSTANTS Price, PickPolicy
ASSUME /\ Price \in [Pools -> Nat]
       /\ PickPolicy \in {"loss", "expected-cost", "ignore-busy",
                          "ignore-expiry"}

Room(pool) == Ceiling[pool] - Spent(Actual, pool, Epoch(pool, now))
Running(pool) == Occupants(Actual, pool, now)
Ready(job) ==
    /\ starts[job] = -1 /\ Arrival[job] <= now
    /\ \A dep \in Depends[job] :
        starts[dep] >= 0 /\ starts[dep] + Duration[dep] <= now
Pending == {job \in Jobs : starts[job] = -1 /\ Arrival[job] <= now}
(* Admission's answer: every pool the route draws has room for the job.   *)
Fits(job, pool) ==
    \A drawn \in Draws(job, pool) : Cost[job][drawn] <= Room(drawn)
Idle(job, pool) == \A drawn \in Draws(job, pool) :
    Cardinality(Running(drawn)) < Slots[drawn]
Candidates(job) == {pool \in Eligible[job] : Fits(job, pool)}
(* Room the pending demand cannot spend: what admission says would        *)
(* expire unspent. The online pick knows only the work that has arrived.  *)
Surplus(pool) == Room(pool) >= Sum([job \in Jobs |-> Cost[job][pool]],
    {job \in Pending : pool \in Eligible[job]})
Loss(pool) == IF Price[pool] = 0 \/ Surplus(pool) THEN 0 ELSE Price[pool]
PoolEnd(pool) == IF WindowLength[pool] = 0 THEN now + 1
    ELSE (Epoch(pool, now) + 1) * WindowLength[pool]
Least(pools, F(_)) ==
    {pool \in pools : \A other \in pools : F(pool) <= F(other)}
Earliest(pools) == Least(pools, PoolEnd)
(* The pools the job may start on now; none means it waits.               *)
Picks(job) ==
    LET candidates == Candidates(job)
        idle == {pool \in candidates : Idle(job, pool)}
        free == {pool \in idle : Loss(pool) = 0}
        least == Least(candidates, Loss)
    IN CASE PickPolicy = "expected-cost" ->
            Least(candidates, LAMBDA pool : Price[pool]) \cap idle
       [] PickPolicy = "ignore-busy" -> Earliest(least) \cap idle
       [] PickPolicy = "ignore-expiry" ->
            IF free # {} THEN free ELSE least \cap idle
       [] OTHER ->
            IF free # {} THEN Earliest(free)
            ELSE Earliest(least \cap idle)

PickInit ==
    /\ now = 0
    /\ starts = [job \in Jobs |-> -1]
    /\ routes = [job \in Jobs |-> CHOOSE pool \in Pools : TRUE]
    /\ dispatchedPriority = [job \in Jobs |-> 0]
    /\ plan = [job \in Jobs |-> [at |-> -1,
                                 pool |-> CHOOSE pool \in Pools : TRUE]]
PickLaunch(job, pool) ==
    /\ now < Horizon /\ Ready(job) /\ pool \in Picks(job)
    /\ starts' = [starts EXCEPT ![job] = now]
    /\ routes' = [routes EXCEPT ![job] = pool]
    /\ UNCHANGED <<now, plan, dispatchedPriority>>
(* Time passes only when the pick starts nothing: no idling by choice.    *)
PickTick ==
    /\ now < Horizon
    /\ ~\E job \in Jobs : Ready(job) /\ Picks(job) # {}
    /\ now' = now + 1
    /\ UNCHANGED <<starts, routes, plan, dispatchedPriority>>
PickNext ==
    PickTick \/ \E job \in Jobs, pool \in Pools : PickLaunch(job, pool)
PickSpec == PickInit /\ [][PickNext]_vars /\ WF_vars(PickNext)
==========================================================================
