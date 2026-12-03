\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------- MODULE atime_matrix_direct_without_onoatime ---------------
(***************************************************************************)
(* Not the code (step 25.28g): "dcfs-direct" opening its own file without  *)
(* O_NOATIME, so its reads stamp the backing (file_accessed).              *)
(*                                                                         *)
(* Put in by DirectNoatime <- Off, "dcfs-direct" at normal durability      *)
(* under strictatime on ext4. Expected: NoAtimeSpinupBeforeExpiry is       *)
(* violated: the kernel's writeback of the stamped inode spins the disk    *)
(* up before any expiry.                                                   *)
(***************************************************************************)
EXTENDS atime_matrix

Off == FALSE
=============================================================================
