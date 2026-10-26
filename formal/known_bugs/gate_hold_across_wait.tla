\* SPDX-License-Identifier: MIT
----------------------- MODULE gate_hold_across_wait ------------------------
(***************************************************************************)
(* Known bug: the gate before its supervisor. A claim that did not fit     *)
(* held admission and the units it had taken while it waited on each       *)
(* occupied unit in index order, so no other gate could be admitted, even  *)
(* for a free unit (BugHoldAcrossWait). Two heavy gates, one occupying     *)
(* units the other needs. Expected: WaiterReleasesAdmission is violated:   *)
(* the second gate blocks on a unit while it holds admission (and          *)
(* WaiterHoldsNoUnits: while it holds the units it took).                  *)
(***************************************************************************)
EXTENDS MCgate
=============================================================================
