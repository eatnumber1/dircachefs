\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------- MODULE relink_held_unmarked -------------------------
(***************************************************************************)
(* Not the code: the relink of a removed F that a read-only open holds     *)
(* gives F its row back, unknown and dirty for a mutation, but writes no   *)
(* held_inodes row.                                                        *)
(*                                                                         *)
(* Put in by RelinkHeldMark <- FALSE. Expected: CrashSafe is violated: a   *)
(* sync point clears the relinked row (its attributes are unknown), a      *)
(* read stamps F's access time in memory, the daemon dies; the start finds *)
(* no held row, so no late close, and a refresh records the unwritten      *)
(* access time clean (cache ahead after a power loss). The relink must     *)
(* write the held row a cold open would have (known_bugs/                  *)
(* held_mark_cold_unknown_unmarked is the same hole at the open).          *)
(***************************************************************************)
EXTENDS MC

RelinkNeverMarks == FALSE
=============================================================================
