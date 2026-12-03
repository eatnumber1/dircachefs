\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE gate_hold_through_program ----------------------
(***************************************************************************)
(* Known bug, not the code: a gate that holds a `bazel run`'s units for    *)
(* the whole life of its program (BugHoldThroughProgram), as the gate did  *)
(* before a run let go of its units ahead of its program. A program that   *)
(* runs Bazel through the gate again is a nested gate that claims while    *)
(* its parent holds its own. Expected: a deadlock (a run of weight 2 fills *)
(* two units; its nested gate of weight 1 waits for a unit that only the   *)
(* run's end would free; two runs of weight 2 on four units do the same to *)
(* each other).                                                            *)
(***************************************************************************)
EXTENDS MCgate
=============================================================================
