\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE atime_matrix_sync_drops_pending -------------------
(***************************************************************************)
(* Not the code (step 25.28g): a sync point that clears a pending atime   *)
(* without applying it to the backing.                                     *)
(*                                                                         *)
(* Put in by SyncApplies <- Off, "dcfs-direct" at normal durability under  *)
(* strictatime on ext4. Expected: BackingAgrees is violated: the row says  *)
(* the access's atime and the backing never gets it.                       *)
(***************************************************************************)
EXTENDS atime_matrix

Off == FALSE
=============================================================================
