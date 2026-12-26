\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE app_sync_fsync_answers_early -------------------
(***************************************************************************)
(* Not the code: an fsync answered OK before what it covers is durable on  *)
(* the backing, or with no fsync of the backing at all.                    *)
(*                                                                         *)
(* Re-introduced by BugFsyncAnswersEarly. Expected: FsyncKept is violated: *)
(* a write, the fsync, a power loss.                                       *)
(***************************************************************************)
EXTENDS app_sync
=============================================================================
