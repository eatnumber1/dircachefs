\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE cachefs_wal_ckpt_no_db_sync --------------------
(***************************************************************************)
(* Known bug: a checkpoint that ends (nBackfill = mxFrame) without an      *)
(* fsync of the database file (walCheckpoint's sqlite3OsSync of pDbFd).    *)
(* Re-introduced by BugCkptNoDbSync. Expected: CrashSound is violated: a   *)
(* commit, a checkpoint, a commit that restarts the WAL; a crash keeps the *)
(* new header and loses the copied pages, so the database is older than    *)
(* the checkpoint's durable point.                                         *)
(***************************************************************************)
EXTENDS cachefs_wal
=============================================================================
