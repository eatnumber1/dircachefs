\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE mapping_only_unmarked -----------------------
(***************************************************************************)
(* The code before row F3014: a writable open writes no held_inodes row,   *)
(* so a file reached only through a shared mapping after its last          *)
(* writable release is known to the next start only by its mutation's     *)
(* dirty row, which a sync point clears.                                   *)
(*                                                                         *)
(* Put in by WrittenHoldMark <- NoWrittenHoldMark. Expected:               *)
(* DeadConnUnknown is violated: F opened for writing and mapped, the open  *)
(* released, a sync point clears F's row, the daemon dies with the mapping *)
(* left on the dead mount, the start finds no row saying F may still       *)
(* change, and a getattr records F's attributes current while the mapping  *)
(* may still store to F.                                                   *)
(***************************************************************************)
EXTENDS MC

NoWrittenHoldMark(d) == d
=============================================================================
