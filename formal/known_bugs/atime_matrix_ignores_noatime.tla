\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE atime_matrix_ignores_noatime -------------------
(***************************************************************************)
(* Not the code (step 25.28g): dcfs computing atimes under a noatime      *)
(* mount.                                                                  *)
(*                                                                         *)
(* Put in by HonoursNoatime <- Off, "dcfs-direct" at normal durability     *)
(* under noatime on ext4. Expected:                                        *)
(*  - NoAtimeOnlySpinup is violated (atime_matrix_ignores_noatime.cfg):    *)
(*    the sync point applies the computed atime and spins the disk up;     *)
(*  - KernelFlagsKept is violated                                          *)
(*    (atime_matrix_ignores_noatime_flag.cfg): it stamps X even under      *)
(*    FS_NOATIME_FL.                                                       *)
(***************************************************************************)
EXTENDS atime_matrix

Off == FALSE
=============================================================================
