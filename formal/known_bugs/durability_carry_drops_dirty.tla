\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE durability_carry_drops_dirty --------------------
(***************************************************************************)
(* Not the code: a start after an orderly stop, on the same boot over the  *)
(* same instance of the backing, drops the dirty set instead of carrying   *)
(* it (StartRun's CarryDirty), as it could while the stop synced the       *)
(* backing (before russ's ruling of 2026-12-22). The backing's changes not *)
(* yet durable are then covered by no row, and a power loss leaves the     *)
(* cache naming a state the backing lost.                                  *)
(*                                                                         *)
(* Put in by CarriedDirty <- NothingCarried. Expected: UnsyncedIsDirty is  *)
(* violated: a phase 1, its change in the backing's page cache, the stop   *)
(* and the start.                                                          *)
(***************************************************************************)
EXTENDS durability

NothingCarried == FALSE
=============================================================================
