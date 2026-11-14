\* SPDX-License-Identifier: MIT
------------------ MODULE MC_admission_quota_reference ------------------
(* Small reference inputs, not production estimates or policy constants. *)
EXTENDS admission_quota_reference
CONSTANT FixtureWindow
FixtureJobs == {"coordinator", "worker", "later"}
FixturePools == {"turn", "worker"}
FixtureArrival == [job \in FixtureJobs |-> IF job = "later" THEN 2 ELSE 0]
FixtureEligible == [job \in FixtureJobs |->
    IF job = "worker" THEN {"worker"} ELSE {"turn"}]
FixtureDepends == [job \in FixtureJobs |->
    IF job = "worker" THEN {"coordinator"} ELSE {}]
FixtureDuration == [job \in FixtureJobs |-> 1]
FixtureCost == [job \in FixtureJobs |-> [pool \in FixturePools |-> 1]]
FixtureWindows == [pool \in FixturePools |-> FixtureWindow]
FixtureCeiling == [pool \in FixturePools |-> 1]
FixtureSlots == [pool \in FixturePools |-> 1]
FixturePriority == [job \in FixtureJobs |->
    IF job = "worker" THEN 1 ELSE 3]
ScarceJobs == {"higher", "lower"}
ScarcePools == {"turn"}
ScarceArrival == [job \in ScarceJobs |-> 0]
ScarceEligible == [job \in ScarceJobs |-> ScarcePools]
ScarceDepends == [job \in ScarceJobs |-> {}]
ScarceDuration == [job \in ScarceJobs |-> 1]
ScarceCost == [job \in ScarceJobs |-> [pool \in ScarcePools |-> 1]]
ScarceWindows == [pool \in ScarcePools |-> FixtureWindow]
ScarceCeiling == [pool \in ScarcePools |-> 1]
ScarceSlots == [pool \in ScarcePools |-> 1]
ScarcePriority == [job \in ScarceJobs |->
    IF job = "higher" THEN 1 ELSE 3]
RouteJobs == {"flexible", "pinned"}
RoutePools == {"turn", "worker"}
RouteArrival == [job \in RouteJobs |-> 0]
RouteEligible == [job \in RouteJobs |->
    IF job = "pinned" THEN {"turn"} ELSE RoutePools]
RouteDepends == [job \in RouteJobs |-> {}]
RouteDuration == [job \in RouteJobs |-> 1]
RouteCost == [job \in RouteJobs |-> [pool \in RoutePools |-> 1]]
RouteWindows == [pool \in RoutePools |-> FixtureWindow]
RouteCeiling == [pool \in RoutePools |-> 1]
RouteSlots == [pool \in RoutePools |-> 1]
RoutePriority == [job \in RouteJobs |-> 3]
=======================================================================
