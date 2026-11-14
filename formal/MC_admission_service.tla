\* SPDX-License-Identifier: MIT
---------------------- MODULE MC_admission_service ----------------------
(* All numbers here are small exhaustive-test inputs, not production     *)
(* parameter defaults. Purpose/config values are tracked separately.      *)
EXTENDS admission_service
CONSTANT Fixture, WaitBound
FixtureJobs == IF Fixture = "single" THEN {"a"}
    ELSE IF Fixture = "shared" THEN {"a", "b", "c"}
    ELSE {"a", "b", "c", "d"}
FixtureClass == [job \in FixtureJobs |->
    CASE job = "c" -> 1 [] job = "d" -> 2 [] OTHER -> 3]
FixtureDepends == [job \in FixtureJobs |-> IF Fixture = "chain" THEN
    CASE job = "c" -> {"b"} [] job = "b" -> {"a"} [] OTHER -> {}
    ELSE {}]
FixtureExempt == IF Fixture = "shared" THEN {"c"} ELSE {}
FixtureArrival == [job \in FixtureJobs |->
    IF Fixture = "arrival" /\ job = "c" THEN 2 ELSE 0]
FixtureDuration == [job \in FixtureJobs |->
    IF Fixture = "chain" /\ job = "a" THEN 2 ELSE 1]
FixtureCost == [job \in FixtureJobs |-> 1]
FixtureCeiling == IF Fixture = "shared" THEN 2 ELSE Cardinality(FixtureJobs)
FixturePurpose == [job \in FixtureJobs |->
    IF job = "a" THEN "watcher" ELSE "work"]
FixtureHorizon == WaitBound + 7
BlockerFirst == Fixture = "chain" /\ now > 0 => starts["a"] = 0
==========================================================================
