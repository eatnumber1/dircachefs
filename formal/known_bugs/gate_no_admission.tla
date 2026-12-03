\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------- MODULE gate_no_admission --------------------------
(***************************************************************************)
(* Known bug, not the code: a claim without admission (BugNoAdmission).    *)
(* Two heavy gates on a budget of two units scan together, each takes one  *)
(* unit, and each blocks in flock on the unit the other holds, keeping its *)
(* own. Expected: EveryGateEnds is violated (the gates are stuck: the      *)
(* check of deadlocks is off in the cell, so that the property is what     *)
(* fails). It is why a partial claim crosses a wait only under admission.  *)
(***************************************************************************)
EXTENDS MCgate
=============================================================================
