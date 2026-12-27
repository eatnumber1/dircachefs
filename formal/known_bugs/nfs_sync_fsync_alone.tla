\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE nfs_sync_fsync_alone ----------------------
(***************************************************************************)
(* The code before row F3118: a sync point on an NFS mount fsynced the     *)
(* file and made no syncfs after it.                                       *)
(*                                                                         *)
(* Expected: DurableIfConcluded is violated: the COMMIT is refused, the    *)
(* inode goes and the file's error with it, and the fsync returns 0.       *)
(***************************************************************************)
EXTENDS nfs_sync
=============================================================================
