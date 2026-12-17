\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE cachefs_wal_no_ckpt_at_open ---------------------
(***************************************************************************)
(* Known bug: a start that commits before its checkpoint, as dcfs did      *)
(* before F1565 (Migrate, RecoverDirty and ForgetUnnamedRows committed     *)
(* transactions computed from the recovered database, which may repeat a   *)
(* lost commit's bytes). Re-introduced by BugNoCkptAtOpen. Expected:       *)
(* CrashSound is violated: commits 1, 2 and 3 of page 1 in slots 1 to 3; a *)
(* crash keeps slots 1 and 3 and loses slot 2, and recovery keeps commit   *)
(* 1; a commit writes commit 2's bytes again into slot 2, and a crash may  *)
(* now recover commit 3, which this run never made.                        *)
(***************************************************************************)
EXTENDS cachefs_wal
=============================================================================
