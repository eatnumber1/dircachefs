\* SPDX-License-Identifier: MIT
-------------- MODULE MC_admission_dependency_reference --------------
EXTENDS admission_dependency_reference
CONSTANTS FixtureWorkerWindow, FixtureLongCeiling, FixtureShortCeiling,
          FixtureWorkerSlots, FixtureWorkerDuration
(* Main 397: the worker pools' slots and the worker duration vary so a    *)
(* k-slot leaf and a metered leaf (slots at least the workers, quota-     *)
(* bound) are configurations beside the single-slot ones.                *)
FixtureJobs == {"coordinate-a", "coordinate-b", "worker-a", "worker-b",
                "unrelated"}
FixtureWorkers == {"worker-a", "worker-b"}
FixturePools == {"coordinator", "short", "long"}
FixtureArrival == [job \in FixtureJobs |->
    CASE job = "coordinate-b" -> 2 [] job = "worker-a" -> 1
      [] job = "worker-b" -> 3 [] OTHER -> 0]
Deadline(job) == CASE job = "coordinate-a" -> 1
    [] job = "worker-a" -> 2 [] job = "coordinate-b" -> 3 [] OTHER -> 4
FixtureEligible == [job \in FixtureJobs |->
    IF job \in FixtureWorkers THEN {"short"} ELSE {"coordinator"}]
FixtureDepends == [job \in FixtureJobs |->
    CASE job = "worker-a" -> {"coordinate-a"}
      [] job = "worker-b" -> {"coordinate-b"} [] OTHER -> {}]
FixtureDuration == [job \in FixtureJobs |->
    IF job \in FixtureWorkers THEN FixtureWorkerDuration ELSE 1]
FixtureCost == [job \in FixtureJobs |-> [pool \in FixturePools |->
    IF job \in FixtureWorkers THEN
        IF pool \in {"short", "long"} THEN 1 ELSE 0
    ELSE IF pool = "coordinator" THEN 2 ELSE 0]]
FixtureWindows == [pool \in FixturePools |->
    IF pool = "short" THEN FixtureWorkerWindow ELSE 4]
FixtureCeiling == [pool \in FixturePools |->
    CASE pool = "coordinator" -> 4 [] pool = "long" -> FixtureLongCeiling
      [] OTHER -> FixtureShortCeiling]
FixtureSlots == [pool \in FixturePools |->
    IF pool = "coordinator" THEN 1 ELSE FixtureWorkerSlots]
FixturePriority == [job \in FixtureJobs |->
    IF job \in FixtureWorkers THEN 1 ELSE 3]

(* Enumerate every arrival/deadline/route-feasible choice, with one       *)
(* canonical route for an unscheduled job. Other unscheduled routes have *)
(* no effect on spending, utility, prerequisites or occupancy. This      *)
(* avoids enumerating physically impossible choices in the tiny fixture. *)
Choices(job) == {[at |-> -1, pool |-> CHOOSE pool \in Pools : TRUE]} \cup
    {[at |-> time, pool |-> pool] : time \in Arrival[job]..(Deadline(job) - 1),
                                    pool \in Eligible[job]}
RECURSIVE Enumerate(_)
Enumerate(pending) == IF pending = {} THEN
    {[job \in Jobs |-> [at |-> -1, pool |-> CHOOSE pool \in Pools : TRUE]]}
    ELSE LET job == CHOOSE job \in pending : TRUE IN
        {[schedule EXCEPT ![job] = choice] :
            schedule \in Enumerate(pending \ {job}), choice \in Choices(job)}
DependencySchedules == Enumerate(Jobs)
DependencyPolicyPlans == IF Policy = "greedy-coordinator" THEN
    {schedule \in FeasibleSchedules : schedule["unrelated"].at = 0}
    ELSE IntentSchedules
(* The oracle's supply at the start is production's closed form          *)
(* (admission_dependencies.joint_supply), and is fully funded.            *)
InitialJointSupply == now = 0 /\ starts = [job \in Jobs |-> -1] =>
    JointSupply = ClosedFormSupply
FullyFundedAtStart == now = 0 /\ starts = [job \in Jobs |-> -1] =>
    ReservedCoordinatorPoints = CoordinatorPointsPerUnit * ClosedFormSupply
FutureSupplyNeedsFunding ==
    now = 0 /\ FixtureWorkerWindow = 0 /\ FixtureLongCeiling > 0 =>
        /\ DependencyClaims = {}
        /\ ReservedCoordinatorPoints > 0
=======================================================================
