\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------ MODULE sync_kept_row_drives ------------------------
(***************************************************************************)
(* Not the code: F's row, kept for a dead connection, drives periodic sync *)
(* points (row F3020, the code before it).                                 *)
(*                                                                         *)
(* Put in by DrivesWhileKept <- KeptRowsDrive. Expected:                   *)
(* PeriodicPointHasWork is violated: F open for writing at a stop, the     *)
(* next start keeps F while the dead connection lives (`dheld`), and a     *)
(* periodic point runs for F's row alone, which it cannot clear: one more  *)
(* syncfs, and a disk awake, each expiry.                                  *)
(***************************************************************************)
EXTENDS MC

KeptRowsDrive == TRUE
=============================================================================
