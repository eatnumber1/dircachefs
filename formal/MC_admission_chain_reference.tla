\* SPDX-License-Identifier: MIT
---------------- MODULE MC_admission_chain_reference ----------------
(* A two-level chain: "top" (Brooks) dispatches through "sub" (a        *)
(* sub-foreman) to workers that draw on two co-drawn pools (a five-hour *)
(* and a week meter) or on a zero-window slot pool. Seats move between  *)
(* "max" and "plus", whose rates differ, so a move re-prices.           *)
EXTENDS admission_chain_reference
CONSTANTS FixtureTopTokens, FixtureLeaf, FixtureWeek
FixtureLevels == {"top", "sub"}
FixtureDepth == [level \in FixtureLevels |-> IF level = "top" THEN 2 ELSE 1]
FixturePools == {"max", "plus", "short", "week"}
FixtureSeats == [level \in FixtureLevels |->
    IF level = "top" THEN "max" ELSE "plus"]
FixtureCeiling == [pool \in FixturePools |->
    CASE pool = "short" -> 3 [] pool = "week" -> FixtureWeek [] OTHER -> 5]
FixtureRate == [pool \in FixturePools |->
    CASE pool = "max" -> 1 [] pool = "plus" -> 2 [] OTHER -> 0]
FixtureTokens == [level \in FixtureLevels |->
    IF level = "top" THEN FixtureTopTokens ELSE 1]
(* "metered": one point of each co-drawn worker meter per job. "slots": *)
(* the workers' pool is free and only its slot-seconds bound the jobs.  *)
FixtureLeafCost == [pool \in FixturePools |->
    IF FixtureLeaf = "metered" /\ pool \in {"short", "week"} THEN 1 ELSE 0]
FixtureSlotJobs == IF FixtureLeaf = "slots" THEN 2 ELSE 3
=======================================================================
