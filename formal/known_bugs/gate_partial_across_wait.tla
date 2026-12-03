\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE gate_partial_across_wait ----------------------
(***************************************************************************)
(* Known bug, a candidate fix, not the code. A claim that does not fit     *)
(* lets go of admission but keeps the units it took while it waits         *)
(* (BugPartialAcrossWait). Two heavy gates on a budget of two units each   *)
(* take one and wait for the other for ever. Expected: TLC reports a       *)
(* deadlock: both gates wait, each for the unit the other holds.           *)
(***************************************************************************)
EXTENDS MCgate
=============================================================================
