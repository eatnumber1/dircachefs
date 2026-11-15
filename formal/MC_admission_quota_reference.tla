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
(* F970: two jobs of one priority that conflict, one nearer landing, and  *)
(* an urgent one of a higher priority but the farthest stage.             *)
StageJobs == {"urgent", "near", "far"}
StagePools == {"turn"}
StageArrival == [job \in StageJobs |-> 0]
StageEligible == [job \in StageJobs |-> StagePools]
StageDepends == [job \in StageJobs |-> {}]
StageDuration == [job \in StageJobs |-> 1]
StageCost == [job \in StageJobs |-> [pool \in StagePools |-> 1]]
StageWindows == [pool \in StagePools |-> FixtureWindow]
StageCeiling == [pool \in StagePools |-> 2]
StageSlots == [pool \in StagePools |-> 1]
StagePriority == [job \in StageJobs |->
    IF job = "urgent" THEN 2 ELSE 3]
StageOf(job) == CASE job = "near" -> 1 [] job = "far" -> 4 [] OTHER -> 5
(* The fixture's outcome, independent of Utility: the urgent job and the  *)
(* one nearer landing run, and the quota left for neither is the far one. *)
NearerLandingFirst == now = Horizon =>
    /\ starts["urgent"] >= 0 /\ starts["near"] >= 0 /\ starts["far"] = -1
=======================================================================
