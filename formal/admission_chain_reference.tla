\* SPDX-License-Identifier: MIT
------------------ MODULE admission_chain_reference ------------------
(* Main 392-393: funding a coordinator chain and following seat moves.  *)
(* Each level of the dispatch tree (Main over Brooks over a sub-foreman  *)
(* over the workers) pays its own measured tokens per dependent job,    *)
(* priced at the rates of the pools its seat draws now. Admission       *)
(* checks happen between seat moves and other spend; a check publishes  *)
(* each level's reservation and the stranded-supply breaches. Windows   *)
(* and resets are the dependency reference's subject, not this one's:  *)
(* here every pool is in one window until the horizon.                  *)
EXTENDS Naturals, FiniteSets
(* Main 398-400: a seat is a provider that may draw several co-drawn      *)
(* pools (Claude's session and week meters), and may draw the workers'   *)
(* own pools. Main is the root level of every chain (Main 400).          *)
CONSTANTS Levels, Depth, Pools, Seats, SeatDraws, Primary, InitialSeat,
          Ceiling, Rate, TokensPerJob, LeafCost, SlotJobs, Demand, MaxMoves,
          Policy
VARIABLES seat, used, moves, reserved, breaches, fresh
vars == <<seat, used, moves, reserved, breaches, fresh>>

ASSUME /\ IsFiniteSet(Levels) /\ Levels # {}
       /\ Depth \in [Levels -> Nat \ {0}]
       /\ IsFiniteSet(Pools) /\ IsFiniteSet(Seats)
       /\ SeatDraws \in [Seats -> (SUBSET Pools) \ {{}}]
       /\ Primary \in [Seats -> Pools]
       /\ \A provider \in Seats : Primary[provider] \in SeatDraws[provider]
       /\ InitialSeat \in [Levels -> Seats]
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
(* Tokens are provider-neutral; a level pays its tokens per job in every *)
(* pool its seat draws, at that pool's rate (the measure producer's      *)
(* fitted points per cached read).                                       *)
Price(draws, assign, level, pool) ==
    IF pool \in draws[assign[level]] THEN TokensPerJob[level] * Rate[pool]
    ELSE 0
PointsPerJob(level, pool) == Price(SeatDraws, seat, level, pool)

(* The oracle: the jobs the whole chain can run with the live seats.     *)
(* Every level and the workers' own pools must fit, in every pool at    *)
(* once; a slot pool (zero window, as Yubaba) bounds jobs by free        *)
(* slot-seconds / job duration.                                          *)
Need(assign, pool) == LeafCost[pool] + SumOver(
    [level \in Levels |-> Price(SeatDraws, assign, level, pool)], Levels)
Fits(n, assign, levels) == /\ n <= SlotJobs
    /\ \A pool \in Pools : n * (LeafCost[pool] + SumOver(
        [level \in Levels |-> Price(SeatDraws, assign, level, pool)],
        levels)) <= Remaining(pool)
Reachable == Max({n \in 0..Demand : Fits(n, seat, Levels)})
LeafOnly == Max({n \in 0..Demand : Fits(n, seat, {})})

(* The policy under check computes by division, not by the oracle's      *)
(* enumeration. Known bugs: "one-hop" funds only the workers' own        *)
(* coordinator; "config-seat" prices each level at its configured seat;  *)
(* "one-meter" prices a seat at one of its meters only; "disjoint"       *)
(* leaves the workers' cost out of a pool a seat also draws; "rootless"  *)
(* funds every level but the root (Main, before Main 400); "one-breach"  *)
(* reports only one of the binding levels and pools.                     *)
PolicySeat == IF Policy = "config-seat" THEN InitialSeat ELSE seat
PolicyDraws == IF Policy = "one-meter"
    THEN [provider \in Seats |-> {Primary[provider]}] ELSE SeatDraws
Root == Max({Depth[level] : level \in Levels})
Counted(level) == /\ Policy # "one-hop" \/ Depth[level] = 1
                  /\ Policy # "rootless" \/ Depth[level] < Root
PolicyPrice(level, pool) == IF Counted(level)
    THEN Price(PolicyDraws, PolicySeat, level, pool) ELSE 0
PolicyLeaf(pool) == IF Policy = "disjoint" /\ \E level \in Levels :
        pool \in PolicyDraws[PolicySeat[level]]
    THEN 0 ELSE LeafCost[pool]
PolicyNeed(pool) == PolicyLeaf(pool) + SumOver(
    [level \in Levels |-> PolicyPrice(level, pool)], Levels)
PolicyJobs(need) == Min({Demand, SlotJobs} \cup
    {Remaining(pool) \div need[pool] : pool \in {p \in Pools : need[p] > 0}})
PolicyReachable == PolicyJobs([pool \in Pools |-> PolicyNeed(pool)])
PolicyLeafOnly == PolicyJobs(LeafCost)
PolicyReserve == [level \in Levels |-> [pool \in Pools |->
    PolicyReachable * PolicyPrice(level, pool)]]
(* A level whose pool cannot fund one more job strands the supply below  *)
(* it. Every binding level and pool is named; none when nothing strands. *)
AllBreaches == IF PolicyLeafOnly <= PolicyReachable THEN {} ELSE
    {[level |-> level, pool |-> pool,
      stranded |-> PolicyLeafOnly - PolicyReachable] :
        <<level, pool>> \in {<<l, p>> \in Levels \X Pools :
            /\ PolicyPrice(l, p) > 0
            /\ (PolicyReachable + 1) * PolicyNeed(p) > Remaining(p)}}
PolicyBreaches == IF Policy = "one-breach" /\ AllBreaches # {}
    THEN {CHOOSE breach \in AllBreaches : TRUE} ELSE AllBreaches

Init ==
    /\ seat = InitialSeat
    /\ used = [pool \in Pools |-> 0]
    /\ moves = 0
    /\ reserved = [level \in Levels |-> [pool \in Pools |-> 0]]
    /\ breaches = {}
    /\ fresh = FALSE
(* A coordinator's seat moves to another provider (Main 393). *)
Move(level, provider) ==
    /\ moves < MaxMoves /\ provider # seat[level]
    /\ seat' = [seat EXCEPT ![level] = provider]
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
Next == Check \/ (\E level \in Levels, provider \in Seats :
        Move(level, provider))
    \/ (\E pool \in Pools : Spend(pool))
Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ seat \in [Levels -> Seats] /\ moves \in 0..MaxMoves
    /\ used \in [Pools -> Nat] /\ fresh \in BOOLEAN
    /\ reserved \in [Levels -> [Pools -> Nat]]

(* The jobs the published reservations fund at every level, read at the  *)
(* live seat: a reservation left in a pool the seat no longer draws      *)
(* funds nothing, and a seat drawing several pools needs all of them.    *)
LevelFunds(level) == Min({Demand} \cup
    {reserved[level][pool] \div PointsPerJob(level, pool) :
        pool \in {p \in Pools : PointsPerJob(level, p) > 0}})
FundedJobs == Min({LevelFunds(level) : level \in Levels} \cup {Demand})

(* P1 across levels: after a check every level has funded every job the  *)
(* whole chain can reach, so no level's quota strands the levels below.  *)
ChainConservation == fresh => FundedJobs >= Reachable
(* No level holds more than the chain can use; a level whose measured    *)
(* cost is zero (a sub-foreman running its own queue) holds nothing.     *)
NoIdleReservation == fresh => \A level \in Levels, pool \in Pools :
    reserved[level][pool] <= Reachable * PointsPerJob(level, pool)
(* A seat move re-homes and re-prices the reservation at the next check. *)
ReservationFollowsSeat == fresh => \A level \in Levels, pool \in Pools :
    reserved[level][pool] > 0 => pool \in SeatDraws[seat[level]]
(* The holds and the reachable workers' own spend fit every pool, a pool *)
(* a seat shares with the workers included: so the chain's own workers   *)
(* are never refused by its holds.                                       *)
ReservationsFit == fresh => \A pool \in Pools :
    Reachable * LeafCost[pool] + SumOver(
        [level \in Levels |-> reserved[level][pool]], Levels)
        <= Remaining(pool)
(* Stranding is reported, each reported level and pool binds, and every *)
(* level priced in a pool that binds is reported.                       *)
Binds(level, pool) == /\ PointsPerJob(level, pool) > 0
                      /\ (Reachable + 1) * Need(seat, pool) > Remaining(pool)
StrandingReported == fresh =>
    /\ (LeafOnly > Reachable) = (breaches # {})
    /\ \A breach \in breaches :
        /\ breach.stranded = LeafOnly - Reachable
        /\ breach.pool \in SeatDraws[seat[breach.level]]
        /\ (Reachable + 1) * Need(seat, breach.pool) > Remaining(breach.pool)
    /\ LeafOnly > Reachable => \A level \in Levels, pool \in Pools :
        Binds(level, pool) => \E breach \in breaches :
            breach.level = level /\ breach.pool = pool

(* Reachability witnesses: each must be violated, so the fixture really  *)
(* strands supply and really re-homes a priced reservation after a move. *)
NeverStranded == breaches = {}
NeverRehomed == ~(fresh /\ \E level \in Levels :
    /\ seat[level] # InitialSeat[level]
    /\ \E pool \in Pools : reserved[level][pool] > 0)
=======================================================================
