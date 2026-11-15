\* SPDX-License-Identifier: MIT
-------------------- MODULE MC_admission_pick_loss --------------------
(* Small reference inputs, not production estimates or policy constants. *)
EXTENDS admission_pick_loss
(* Main 431's red: "a" holds the one free slot past the horizon, and the *)
(* paid window, whose room is surplus, expires unspent if "b" queues.    *)
BusyJobs == {"a", "b"}
BusyPools == {"free", "paid"}
BusyArrival == [job \in BusyJobs |-> 0]
BusyEligible == [job \in BusyJobs |-> BusyPools]
BusyDepends == [job \in BusyJobs |-> {}]
BusyDuration == [job \in BusyJobs |-> IF job = "a" THEN 3 ELSE 1]
BusyCost == [job \in BusyJobs |-> [pool \in BusyPools |-> 1]]
BusyWindows == [pool \in BusyPools |-> IF pool = "free" THEN 0 ELSE 4]
BusyCeiling == [pool \in BusyPools |-> 2]
BusySlots == [pool \in BusyPools |-> 1]
BusyPriority == [job \in BusyJobs |-> 3]
BusyPrice == [pool \in BusyPools |-> IF pool = "free" THEN 0 ELSE 1]
(* Step (3): "late" arrives when only the long window can take it, so    *)
(* "early" must spend the window that ends first.                        *)
ExpiryJobs == {"early", "late"}
ExpiryPools == {"short", "long"}
ExpiryArrival == [job \in ExpiryJobs |-> IF job = "late" THEN 2 ELSE 0]
ExpiryEligible == [job \in ExpiryJobs |->
    IF job = "late" THEN {"long"} ELSE ExpiryPools]
ExpiryDepends == [job \in ExpiryJobs |-> {}]
ExpiryDuration == [job \in ExpiryJobs |-> 1]
ExpiryCost == [job \in ExpiryJobs |-> [pool \in ExpiryPools |-> 1]]
ExpiryWindows == [pool \in ExpiryPools |-> IF pool = "short" THEN 2 ELSE 4]
ExpiryCeiling == [pool \in ExpiryPools |-> 1]
ExpirySlots == [pool \in ExpiryPools |-> 1]
ExpiryPriority == [job \in ExpiryJobs |-> 3]
ExpiryPrice == [pool \in ExpiryPools |-> 0]
=======================================================================
