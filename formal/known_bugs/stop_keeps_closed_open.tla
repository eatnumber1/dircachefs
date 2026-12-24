\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE stop_keeps_closed_open -----------------------
(***************************************************************************)
(* The code until 2026-12-24: the stop asks only of the files written in   *)
(* the run whether a program still has them open (StopEndsHold), and       *)
(* leaves the hold of one that is open for all it knows, its RELEASE not   *)
(* read, to the next start.                                                *)
(*                                                                         *)
(* Put in by StopEnds <- WrittenHoldsOnly, in the configuration of         *)
(* MC_spinup_clean_start.cfg. Expected: CleanStartReadsNothing is          *)
(* violated: F opened for reading, a stop, its program's close, and a      *)
(* start that trusts and reads F's inode for the late close.               *)
(***************************************************************************)
EXTENDS spinup

WrittenHoldsOnly(d) == d.fWHold
=============================================================================
