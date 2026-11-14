\* SPDX-License-Identifier: MIT
--------------------- MODULE MC_admission_persistent ---------------------
(* Finite prefix of persistent class-1 saturation, not production values. *)
EXTENDS admission_service
WatcherJob == -1
SaturationJobs == {WatcherJob} \cup 0..6
SaturationClass == [job \in SaturationJobs |->
    IF job = WatcherJob THEN 3 ELSE 1]
SaturationDepends == [job \in SaturationJobs |-> {}]
SaturationArrival == [job \in SaturationJobs |->
    IF job = WatcherJob THEN 0 ELSE job]
SaturationDuration == [job \in SaturationJobs |-> 1]
SaturationCost == [job \in SaturationJobs |-> 1]
SaturationPurpose == [job \in SaturationJobs |->
    IF job = WatcherJob THEN "watcher" ELSE "work"]
(* This assertion deliberately exceeds the finite-burst contract. Its     *)
(* counterexample names the unresolved persistent-demand gap (Main 369).  *)
PersistentClass1DemandServed == now > 1 => starts[WatcherJob] >= 0
PersistentDemandExcluded == ~DemandEnvelope
==========================================================================
