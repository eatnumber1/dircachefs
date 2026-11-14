\* SPDX-License-Identifier: MIT
---------------- MODULE MC_admission_chain_reference ----------------
(* A chain of "top" (Brooks) over "sub" (a sub-foreman), with Main as    *)
(* its root in the cells that set FixtureMain (Main 400). The workers   *)
(* draw on two co-drawn pools (a five-hour and a week meter, "short"    *)
(* and "week") or on a zero-window slot pool. Seats are providers:      *)
(* "max" (the claude provider; with FixtureMaxWeek > 0 it also draws    *)
(* its week meter "maxweek"), "plus", and "go", which draws the         *)
(* workers' own two pools. Rates differ, so a move re-prices.           *)
EXTENDS admission_chain_reference
CONSTANTS FixtureTopTokens, FixtureLeaf, FixtureWeek, FixtureSubSeat,
          FixtureMaxWeek, FixtureMain
FixtureLevels == {"top", "sub"} \cup (IF FixtureMain THEN {"main"} ELSE {})
FixtureDepth == [level \in FixtureLevels |->
    CASE level = "main" -> 3 [] level = "top" -> 2 [] OTHER -> 1]
FixturePools == {"max", "maxweek", "plus", "short", "week"}
FixtureDraws == [provider \in Seats |->
    CASE provider = "max" ->
            IF FixtureMaxWeek > 0 THEN {"max", "maxweek"} ELSE {"max"}
      [] provider = "plus" -> {"plus"}
      [] OTHER -> {"short", "week"}]
FixturePrimary == [provider \in Seats |->
    CASE provider = "max" -> "max" [] provider = "plus" -> "plus"
      [] OTHER -> "short"]
FixtureSeats == [level \in FixtureLevels |->
    IF level = "sub" THEN FixtureSubSeat ELSE "max"]
FixtureCeiling == [pool \in FixturePools |->
    CASE pool = "short" -> 3 [] pool = "week" -> FixtureWeek
      [] pool = "maxweek" -> FixtureMaxWeek [] OTHER -> 5]
FixtureRate == [pool \in FixturePools |->
    IF pool = "plus" THEN 2 ELSE 1]
FixtureTokens == [level \in FixtureLevels |->
    IF level = "top" THEN FixtureTopTokens ELSE 1]
(* "metered": one point of each co-drawn worker meter per job. "slots": *)
(* the workers' pool is free and only its slot-seconds bound the jobs.  *)
FixtureLeafCost == [pool \in FixturePools |->
    IF FixtureLeaf = "metered" /\ pool \in {"short", "week"} THEN 1 ELSE 0]
FixtureSlotJobs == IF FixtureLeaf = "slots" THEN 2 ELSE 3
=======================================================================
