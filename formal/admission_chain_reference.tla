\* SPDX-License-Identifier: MIT
------------------ MODULE admission_chain_reference ------------------
(* Main 392-393: funding a coordinator chain and following seat moves.  *)
(* Each level of the dispatch tree (Brooks over a sub-foreman over the  *)
(* workers) pays its own measured tokens per dependent job, priced at   *)
(* the rate of the pool its seat is on now. Admission checks happen     *)
(* between seat moves and other spend; a check publishes one            *)
(* reservation per level and the stranded-supply breaches. Windows and  *)
(* resets are the dependency reference's subject, not this one's: here  *)
(* every pool is in one window until the horizon.                       *)
EXTENDS Naturals, FiniteSets
CONSTANTS Levels, Depth, Pools, SeatPools, InitialSeat, Ceiling, Rate,
          TokensPerJob, LeafCost, SlotJobs, Demand, MaxMoves, Policy
VARIABLES seat, used, moves, reserved, breaches, fresh
vars == <<seat, used, moves, reserved, breaches, fresh>>

ASSUME /\ IsFiniteSet(Levels) /\ Levels # {}
       /\ Depth \in [Levels -> Nat \ {0}]
       /\ IsFiniteSet(Pools) /\ SeatPools \subseteq Pools
       /\ InitialSeat \in [Levels -> SeatPools]
       /\ Ceiling \in [Pools -> Nat] /\ Rate \in [Pools -> Nat]
       /\ TokensPerJob \in [Levels -> Nat]
       /\ LeafCost \in [Pools -> Nat]
       /\ SlotJobs \in Nat /\ Demand \in Nat /\ MaxMoves \in Nat

RECURSIVE SumOver(_, _)
SumOver(values, domain) == IF domain = {} THEN 0 ELSE
    LET item == CHOOSE item \in domain : TRUE IN
        values[item] + SumOver(values, domain \ {item})
Min(values) == CHOOSE value \in values : \A other \in values : value <= other
Max(values) == CHOOSE value \in values : \A other \in values : value >= other

Remaining(pool) == Ceiling[pool] - used[pool]
(* Tokens are provider-neutral; a level's points come from its seat's   *)
(* pool rate (the measure producer's fitted points per cached read).    *)
PointsPerJob(level, pool) == TokensPerJob[level] * Rate[pool]

(* The oracle: the jobs the whole chain can run with the live seats.     *)
(* Every level and the workers' own pools must fit; a slot pool (zero    *)
(* window, as Yubaba) bounds jobs by free slot-seconds / job duration.   *)
Need(assign, pool) == LeafCost[pool] + SumOver(
    [level \in Levels |-> PointsPerJob(level, pool)],
    {level \in Levels : assign[level] = pool})
Fits(n, assign, levels) == /\ n <= SlotJobs
    /\ \A pool \in Pools : n * (LeafCost[pool] + SumOver(
        [level \in Levels |-> PointsPerJob(level, pool)],
        {level \in levels : assign[level] = pool})) <= Remaining(pool)
Reachable == Max({n \in 0..Demand : Fits(n, seat, Levels)})
LeafOnly == Max({n \in 0..Demand : Fits(n, seat, {})})

(* The policy under check computes by division, not by the oracle's      *)
(* enumeration. "one-hop" funds only the workers' own coordinator;      *)
(* "config-seat" prices and homes each level at its configured seat.    *)
PolicySeat == IF Policy = "config-seat" THEN InitialSeat ELSE seat
Counted(level) == Policy # "one-hop" \/ Depth[level] = 1
PolicyNeed(pool) == LeafCost[pool] + SumOver(
    [level \in Levels |-> PointsPerJob(level, pool)],
    {level \in Levels : Counted(level) /\ PolicySeat[level] = pool})
PolicyJobs(need) == Min({Demand, SlotJobs} \cup
    {Remaining(pool) \div need[pool] : pool \in {p \in Pools : need[p] > 0}})
PolicyReachable == PolicyJobs([pool \in Pools |-> PolicyNeed(pool)])
PolicyLeafOnly == PolicyJobs(LeafCost)
PolicyReserve == [level \in Levels |->
    [pool |-> PolicySeat[level],
     points |-> IF Counted(level)
                THEN PolicyReachable * PointsPerJob(level, PolicySeat[level])
                ELSE 0]]
(* A level whose own pool cannot fund one more job strands the supply    *)
(* below it. Every binding level is named; none when nothing strands.   *)
PolicyBreaches == IF PolicyLeafOnly <= PolicyReachable THEN {} ELSE
    {[level |-> level, pool |-> PolicySeat[level],
      stranded |-> PolicyLeafOnly - PolicyReachable] :
        level \in {l \in Levels : /\ Counted(l)
            /\ PointsPerJob(l, PolicySeat[l]) > 0
            /\ (PolicyReachable + 1) * PolicyNeed(PolicySeat[l])
                > Remaining(PolicySeat[l])}}

Init ==
    /\ seat = InitialSeat
    /\ used = [pool \in Pools |-> 0]
    /\ moves = 0
    /\ reserved = [level \in Levels |-> [pool |-> InitialSeat[level],
                                         points |-> 0]]
    /\ breaches = {}
    /\ fresh = FALSE
(* russ moves a coordinator's seat to another provider (Main 393). *)
Move(level, pool) ==
    /\ moves < MaxMoves /\ pool \in SeatPools /\ pool # seat[level]
    /\ seat' = [seat EXCEPT ![level] = pool]
    /\ moves' = moves + 1 /\ fresh' = FALSE
    /\ UNCHANGED <<used, reserved, breaches>>
(* Spend by anyone shrinks a pool between checks. *)
Spend(pool) ==
    /\ used[pool] < Ceiling[pool]
    /\ used' = [used EXCEPT ![pool] = used[pool] + 1] /\ fresh' = FALSE
    /\ UNCHANGED <<seat, moves, reserved, breaches>>
Check ==
    /\ reserved' = PolicyReserve /\ breaches' = PolicyBreaches
    /\ fresh' = TRUE
    /\ UNCHANGED <<seat, used, moves>>
Next == Check \/ (\E level \in Levels, pool \in Pools : Move(level, pool))
    \/ (\E pool \in Pools : Spend(pool))
Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ seat \in [Levels -> SeatPools] /\ moves \in 0..MaxMoves
    /\ used \in [Pools -> Nat] /\ fresh \in BOOLEAN
    /\ reserved \in [Levels -> [pool : Pools, points : Nat]]

(* The jobs the published reservations fund at every level, read at the  *)
(* live seat: a reservation left in another pool funds nothing there.    *)
LevelFunds(level) == IF PointsPerJob(level, seat[level]) = 0 THEN Demand
    ELSE IF reserved[level].pool # seat[level] THEN 0
    ELSE reserved[level].points \div PointsPerJob(level, seat[level])
FundedJobs == Min({LevelFunds(level) : level \in Levels} \cup {Demand})

(* P1 across levels: after a check every level has funded every job the  *)
(* whole chain can reach, so no level's quota strands the levels below.  *)
ChainConservation == fresh => FundedJobs >= Reachable
(* No level holds more than the chain can use; a level whose measured    *)
(* cost is zero (a sub-foreman running its own queue) holds nothing.     *)
NoIdleReservation == fresh => \A level \in Levels :
    reserved[level].points <= Reachable * PointsPerJob(level, seat[level])
(* A seat move re-homes and re-prices the reservation at the next check. *)
ReservationFollowsSeat == fresh => \A level \in Levels :
    reserved[level].points > 0 => reserved[level].pool = seat[level]
ReservationsFit == fresh => \A pool \in Pools :
    Reachable * LeafCost[pool] + SumOver(
        [level \in Levels |-> reserved[level].points],
        {level \in Levels : reserved[level].pool = pool}) <= Remaining(pool)
StrandingReported == fresh =>
    /\ (LeafOnly > Reachable) = (breaches # {})
    /\ \A breach \in breaches :
        /\ breach.stranded = LeafOnly - Reachable
        /\ breach.pool = seat[breach.level]
        /\ (Reachable + 1) * Need(seat, breach.pool) > Remaining(breach.pool)

(* Reachability witnesses: each must be violated, so the fixture really  *)
(* strands supply and really re-homes a priced reservation after a move. *)
NeverStranded == breaches = {}
NeverRehomed == ~(fresh /\ \E level \in Levels :
    seat[level] # InitialSeat[level] /\ reserved[level].points > 0)
=======================================================================
