\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE gate_run_holds_output_base ---------------------
(***************************************************************************)
(* Known bug, not the code: a `bazel run` whose client is its program      *)
(* holds Bazel's output-base lock while the program runs                   *)
(* (BugRunHoldsOutputBase, with BugHoldThroughProgram: the run whose       *)
(* client is its program), so a nested Bazel client of the same workspace  *)
(* (the `bazel query` of test_first_tool, deleted 2026-12-14, was one)     *)
(* cannot start: the program                                               *)
(* waits for it, and it waits for the lock the program's run holds. There  *)
(* are units to spare (weights 1 and 1 on four units), so it is the lock,  *)
(* not the units. Expected: a deadlock.                                    *)
(***************************************************************************)
EXTENDS MCgate
=============================================================================
