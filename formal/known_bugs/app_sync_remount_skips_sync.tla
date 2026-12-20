\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE app_sync_remount_skips_sync -------------------
(***************************************************************************)
(* The code before row F1643: mount.fuse.dcfs's read-only remount made     *)
(* only the kernel's remount, whose fuse_reconfigure syncs nothing below   *)
(* dcfs, and returned OK.                                                  *)
(*                                                                         *)
(* Re-introduced by BugRemountSkipsSync. Expected: RemountKept is          *)
(* violated: a write, the remount, a power loss.                           *)
(***************************************************************************)
EXTENDS app_sync
=============================================================================
