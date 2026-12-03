\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE rename_sync_clears_e -----------------------
(***************************************************************************)
(* P6-S7: a sync point clears E's dirty row without testing E's guard (the *)
(* mutations of E that began or ended since BeginSync, or are in flight).  *)
(* Put in by overriding SyncClearsE with AlwaysClearsE.                    *)
(*                                                                         *)
(* Expected: ClearOnlyAfterSync is violated: a sync point clears E's row   *)
(* while a rename between D and E is in flight.                            *)
(***************************************************************************)
EXTENDS MC
AlwaysClearsE(r) == TRUE
=============================================================================
