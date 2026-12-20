\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------- MODULE dead_open_unmarked -------------------------
(***************************************************************************)
(* Not the code: a start that finds F open at the crash while a dead       *)
(* connection lives keeps the held row but does not make F's row a         *)
(* mutation's nor forget its capability (DeadOpenRow).                     *)
(*                                                                         *)
(* Put in by DeadOpenRow <- DeadOpenRowNoMut. Expected: see                *)
(* formal/BUILD.bazel's KNOWN_BUGS (the first property TLC finds broken).  *)
(***************************************************************************)
EXTENDS MC

DeadOpenRowNoMut(r) == [r EXCEPT !.fHeldMark = TRUE, !.fKnown = {}]
=============================================================================
