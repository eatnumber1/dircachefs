\* SPDX-License-Identifier: MIT
--------------------- MODULE gate_hold_through_program ----------------------
(***************************************************************************)
(* Known bug, not the code: the gate before F237d held a `bazel run`'s     *)
(* units for the whole life of its program (BugHoldThroughProgram). A      *)
(* program that runs Bazel through the gate again is a nested gate that    *)
(* claims while its parent holds its own. Expected: a deadlock (two runs   *)
(* of weight 2 fill four units; each nested gate of weight 1 waits for a   *)
(* unit that only the other run's end would free).                         *)
(***************************************************************************)
EXTENDS MCgate
=============================================================================
