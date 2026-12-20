\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------- MODULE app_sync_remount_syncs_before_flip ----------------
(***************************************************************************)
(* Not the code (row F1643's choice of order): the daemon's sync point     *)
(* first, then the kernel's read-only remount. A write between the two is  *)
(* in no sync, yet the remount returns OK.                                 *)
(*                                                                         *)
(* Re-introduced by BugRemountSyncsBeforeFlip. Expected: RemountKept is    *)
(* violated: the sync, a write, the flip, a power loss.                    *)
(***************************************************************************)
EXTENDS app_sync
=============================================================================
