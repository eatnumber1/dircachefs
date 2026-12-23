\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------ MODULE sync_dead_open_no_bit ------------------------
(***************************************************************************)
(* Row F3025, the plan before it: arm C with the start's row for a file a  *)
(* dead mount may still write or store to (DeadOpenRow) made without the   *)
(* written bit. The row is a mutation's, so once the dead connection has   *)
(* gone a commit is taken to cover it, though the dead holder's last       *)
(* writes are still in the page cache.                                     *)
(*                                                                         *)
(* Put in by DeadOpenRow <- DeadOpenRowNoBit, in                           *)
(* MC_sync_btrfs_c_mapping.cfg's bounds. Expected: ClearedMeansSynced is   *)
(* violated: an open for writing, a mapping, the last writable release, a  *)
(* sync point that clears the row, a daemon crash, the start (a dead       *)
(* connection: the row again, no bit), a store through the dead mapping,   *)
(* its munmap, the dead connection gone, a sync point whose commit clears  *)
(* the row.                                                                *)
(***************************************************************************)
EXTENDS MC

DeadOpenRowNoBit(r) == [DeadOpenRowCode(r) EXCEPT !.fWritten = r.fWritten]
=============================================================================
