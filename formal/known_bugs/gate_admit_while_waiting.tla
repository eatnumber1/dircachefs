\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE gate_admit_while_waiting ----------------------
(***************************************************************************)
(* Known bug: the gate before 2026-10-31. A claim that did not fit let go  *)
(* of admission, holding nothing, and blocked on the lowest occupied unit  *)
(* (BugAdmitWhileWaiting). Expected: WaiterHoldsAdmission is violated: the *)
(* waiting gate does not hold admission, so a gate that comes later is     *)
(* admitted before it. known_bugs/gate_full_starved.cfg is what that costs *)
(* with a stream of such gates: EveryGateEnds is violated.                 *)
(***************************************************************************)
EXTENDS MCgate
=============================================================================
