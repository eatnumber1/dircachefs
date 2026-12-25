\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE nfs_sync_one_syncfs ----------------------
(***************************************************************************)
(* The code before row F1628's second syncfs: a fresh start on an NFS      *)
(* mount made one, as on a disk.                                           *)
(*                                                                         *)
(* Expected: DurableIfConcluded is violated: the WRITE under way, pass 2   *)
(* finds nothing to write, the WRITE's answer, a return of 0 with no       *)
(* COMMIT answered.                                                        *)
(***************************************************************************)
EXTENDS nfs_sync
=============================================================================
