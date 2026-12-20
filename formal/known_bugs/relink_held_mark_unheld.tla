\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE relink_held_mark_unheld -----------------------
(***************************************************************************)
(* Not the code: the relink of a removed F writes F's held_inodes row      *)
(* whatever holds F, also once the read-only hold that F had while it was  *)
(* removed has ended (its release records nothing: F has no row then).     *)
(*                                                                         *)
(* Put in by RelinkHeldMark <- TRUE. Expected: HeldMarkExact is violated:  *)
(* a held row with no hold. Every invariant of MC_atime_relink_crash.cfg   *)
(* but HeldMarkExact holds with it (README.md, "Removed F and the          *)
(* relink"): such a row costs a late close that                            *)
(* marks F's row atime-dirty, never a wrong record, so the rule is the     *)
(* bookkeeping's, not the cache's correctness.                             *)
(***************************************************************************)
EXTENDS MC

RelinkAlwaysMarks == TRUE
=============================================================================
