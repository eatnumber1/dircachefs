\* SPDX-License-Identifier: MIT
------------------------- MODULE gate_no_admission --------------------------
(***************************************************************************)
(* Known bug, not the code: a claim without admission (BugNoAdmission).    *)
(* Two heavy gates on a budget of two units scan together, each takes one  *)
(* unit and fails, each lets go and waits for the unit the other held, and *)
(* they wake each other for ever. Expected: EveryGateEnds is violated (no  *)
(* deadlock: the gates take steps for ever).                               *)
(***************************************************************************)
EXTENDS MCgate
=============================================================================
