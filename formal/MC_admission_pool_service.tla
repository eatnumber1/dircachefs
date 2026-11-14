\* SPDX-License-Identifier: MIT
------------------- MODULE MC_admission_pool_service -------------------
(* Synthetic slots and points, never production parameter defaults.     *)
EXTENDS admission_pool_service
FixtureJobs == {"coordinator", "unrelated", "worker"}
FixturePools == {"turn", "worker"}
FixtureEligible == [job \in FixtureJobs |->
    IF job = "worker" THEN {"worker"} ELSE {"turn"}]
FixtureClass == [job \in FixtureJobs |-> 2]
FixtureDepends == [job \in FixtureJobs |->
    IF job = "worker" THEN {"coordinator"} ELSE {}]
FixtureCost == [job \in FixtureJobs |->
    [pool \in FixturePools |-> 1]]
FixtureDuration == [job \in FixtureJobs |->
    IF job = "unrelated" THEN 2 ELSE 1]
FixtureWindows == [pool \in FixturePools |->
    IF pool = "turn" THEN 4 ELSE 2]
FixtureCeiling == [pool \in FixturePools |->
    IF pool = "turn" THEN 2 ELSE 1]
FixtureSlots == [pool \in FixturePools |-> 1]
FixtureClaim == [pool \in FixturePools |->
    IF pool = "turn" THEN "coordinator" ELSE "worker"]
IndependentDepends == [job \in FixtureJobs |-> {}]
ZeroWorkerWindow == [pool \in FixturePools |->
    IF pool = "turn" THEN 4 ELSE 0]
=======================================================================
