\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE cachefs_wal_ckpt_no_wal_sync --------------------
(***************************************************************************)
(* Known bug: a checkpoint that copies frames into the database file       *)
(* without first fsyncing the WAL (walCheckpoint's sqlite3OsSync of pWalFd *)
(* before the copy). Re-introduced by BugCkptNoWalSync. Expected:          *)
(* CrashSound is violated: a commit; a checkpoint copies its page into the *)
(* database file; a crash loses the frame from the WAL and cuts the copy,  *)
(* so no frame covers the torn page and recovery opens it.                 *)
(***************************************************************************)
EXTENDS cachefs_wal
=============================================================================
